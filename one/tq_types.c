/*
 * tq_types.c: the checker's types and declarations as Ty and Dcl.
 *
 * The checker names a type by module and text, all types of the source under one module name, and does not tell a local
 * type from a global one. Its function types lack thrown types, global actors and conventions. So a type that holds a
 * function is never made from here; the callers work it out from the declaration instead.
 */
#include "tq_checker.h"
#include "dcl_image.h"

#include <string.h>

/* The module name that the checker gives to all types of the source. */
#define SOURCE_MODULE "Main"

const void *tq_unknown(TqFile *f, const char *why) {
    f->why = why;
    return NULL;
}

const void *tq_unknown_dcl(TqFile *f, const Dcl *d, const char *why) {
    const char *more = dcl_why(f->cx, d);
    return tq_unknown(f, more && *more ? one_printf(f->cx->arena, "%s: %s", why, more) : why);
}

/* ---- Tables ---- */

static uint32_t hash_pointer(const void *p) {
    uint64_t h = (uint64_t)(uintptr_t)p * 0x9E3779B97F4A7C15u;
    return (uint32_t)(h >> 32);
}

static uint32_t map_slot(const TqMap *m, const void *key) {
    uint32_t i = hash_pointer(key) & (m->cap - 1);
    while (m->keys[i] && m->keys[i] != key) i = (i + 1) & (m->cap - 1);
    return i;
}

void *tq_map_get(const TqMap *m, const void *key) {
    return m->cap && key ? m->values[map_slot(m, key)] : NULL;
}

void tq_map_put(Arena *arena, TqMap *m, const void *key, void *value) {
    if (m->count * 2 >= m->cap) {
        TqMap old = *m;
        m->cap = old.cap ? old.cap * 2 : 64;
        m->keys = ONE_NEW_N(arena, const void *, m->cap);
        m->values = ONE_NEW_N(arena, void *, m->cap);
        for (uint32_t i = 0; i < old.cap; ++i) {
            if (!old.keys[i]) continue;
            uint32_t at = map_slot(m, old.keys[i]);
            m->keys[at] = old.keys[i];
            m->values[at] = old.values[i];
        }
    }
    uint32_t at = map_slot(m, key);
    if (!m->keys[at]) ++m->count;
    m->keys[at] = key;
    m->values[at] = value;
}

static uint32_t name_slot(const TqNames *n, StrView name) {
    uint32_t i = sv_hash(name) & (n->cap - 1);
    while (n->items[i].name.ptr && !sv_eq(n->items[i].name, name)) i = (i + 1) & (n->cap - 1);
    return i;
}

void *tq_name_get(const TqNames *n, StrView name) {
    return n->cap && name.len ? n->items[name_slot(n, name)].value : NULL;
}

struct TqName *tq_name(Arena *arena, TqNames *n, StrView name) {
    if (n->count * 2 >= n->cap) {
        TqNames old = *n;
        n->cap = old.cap ? old.cap * 2 : 64;
        n->items = ONE_NEW_N(arena, struct TqName, n->cap);
        for (uint32_t i = 0; i < old.cap; ++i)
            if (old.items[i].name.ptr) n->items[name_slot(n, old.items[i].name)] = old.items[i];
    }
    if (!name.ptr) name = sv_empty();
    struct TqName *slot = &n->items[name_slot(n, name)];
    if (!slot->name.ptr) {
        slot->name = name;
        ++n->count;
    }
    return slot;
}

/* ---- Declarations of the source ---- */

static bool find_name(const AstPattern *p, StrView name, uint32_t *number) {
    if (!p) return false;
    switch (p->kind) {
        case PAT_IDENT:
            if (sv_eq(p->as.ident.name, name)) return true;
            ++*number;
            return false;
        case PAT_VALUE_BINDING: return find_name(p->as.binding.inner, name, number);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i)
                if (find_name(p->as.tuple.elems[i].pat, name, number)) return true;
            return false;
        default: return false;
    }
}

static bool sub_of_name(const AstDecl *d, StrView name, uint32_t *sub) {
    *sub = 0;
    if (d->kind == DECL_ENUM_CASE) {
        for (; *sub < d->as.enum_case.elem_count; ++*sub)
            if (sv_eq(d->as.enum_case.elems[*sub].name.name, name)) return true;
        return false;
    }
    if (d->kind != DECL_VAR && d->kind != DECL_LET) return true;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i)
        if (find_name(d->as.var_decl.bindings[i].pattern, name, sub)) return true;
    return false;
}

static const Dcl *decl_with_sub(TqFile *f, const AstDecl *decl, uint32_t sub) {
    const TqPlace *place = tq_map_get(&f->locals, decl);
    if (place) {
        const Dcl *owner = tq_place_owner(f, place);
        return owner ? dcl_add_local(f->cx, decl, sub, owner) : NULL;
    }
    /* A member of a type in a body is known once that type is. */
    const AstDecl *around = tq_map_get(&f->enclosing, decl);
    if (around && !decl_with_sub(f, around, 0)) return NULL;
    const Dcl *d = dcl_of_ast(f->cx, decl, sub);
    /* The checker reads the library from the same image, so a tree of it says which declaration it is. */
    SdkDeclId id = d || !dcl_sdk_image(f->cx) ? SDK_NONE : sdk_decl_of_ast(dcl_sdk_image(f->cx), decl);
    if (id != SDK_NONE) d = dcl_image_decl(f->cx, id);
    return d ? d : TQ_UNKNOWN(f, "a declaration of the source was not entered");
}

const Dcl *tq_source_decl(TqFile *f, const AstDecl *decl, StrView name) {
    uint32_t sub = 0;
    if (!sub_of_name(decl, name, &sub)) return TQ_UNKNOWN(f, "the declaration does not declare that name");
    return decl_with_sub(f, decl, sub);
}

/* ---- Places ---- */

static bool accessor_kind(StrView kind, DclAcc *out) {
    static const struct { const char *text; DclAcc acc; } kinds[] = {
        {"get", DCL_GET}, {"set", DCL_SET}, {"_modify", DCL_MODIFY}, {"modify", DCL_MODIFY}, {"_read", DCL_READ},
        {"read", DCL_READ}, {"willSet", DCL_WILL_SET}, {"didSet", DCL_DID_SET}, {"init", DCL_INIT_ACC},
        {"unsafeAddress", DCL_ADDRESS}, {"unsafeMutableAddress", DCL_MUT_ADDRESS},
        {"borrow", DCL_BORROW}, {"mutate", DCL_MUTATE}};
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; ++i) {
        if (!sv_eq_cstr(kind, kinds[i].text)) continue;
        *out = kinds[i].acc;
        return true;
    }
    return false;
}

/* The accessors of a local variable ask for its type, which may be that of its initial value. */
static void give_type(TqFile *f, const TqPlace *p, const Dcl *d) {
    if (d->kind != DCL_VAR || !tq_map_get(&f->locals, p->owner_ast)) return;
    for (uint32_t i = 0; i < p->owner_ast->as.var_decl.binding_count; ++i) {
        const AstPatternBinding *b = &p->owner_ast->as.var_decl.bindings[i];
        const bool own = p->accessor >= b->accessors && p->accessor < b->accessors + b->accessor_count;
        if (!own || b->type || b->pattern->kind != PAT_IDENT) continue;
        const Ty *type = tq_type_of(f, tc_pattern_type(f->mod->tc, b->pattern), p->outer);
        if (type) dcl_give_local_type(f->cx, d, type);
    }
}

static const Dcl *owner_of(TqFile *f, const TqPlace *p) {
    if (p->closure) return p->outer ? tq_place_owner(f, p->outer) : dcl_this_module(f->cx);
    if (!p->owner_ast) return dcl_this_module(f->cx);
    const Dcl *d = decl_with_sub(f, p->owner_ast, p->sub);
    if (!d && p->is_initial && (p->owner_ast->kind == DECL_LET || p->owner_ast->kind == DECL_VAR)) {
        uint32_t names = 0;
        for (uint32_t i = 0; i < p->owner_ast->as.var_decl.binding_count; ++i)
            names += tq_pattern_names(p->owner_ast->as.var_decl.bindings[i].pattern);
        if (p->sub >= names) return p->outer ? tq_place_owner(f, p->outer) : dcl_this_module(f->cx);
    }
    DclAcc acc = DCL_GET;
    if (!d || !p->accessor) return d;
    give_type(f, p, d);
    return accessor_kind(p->accessor->kind, &acc) ? dcl_accessor(f->cx, d, acc) : NULL;
}

/* The type or extension that `d` is a member of. */
const Dcl *tq_member_context(const Dcl *d) {
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    const Dcl *up = d ? d->parent : NULL;
    return up && (dcl_is_type(up) || up->kind == DCL_EXTENSION || up->kind == DCL_PROTOCOL) ? up : NULL;
}

static bool uses_outer_self(TqFile *f, const TqPlace *p) {
    return p->closure || (p->owner_ast && tq_map_get(&f->locals, p->owner_ast));
}

static const Ty *self_of(TqFile *f, const TqPlace *p) {
    if (p->is_initial || !p->owner) return NULL;
    if (uses_outer_self(f, p)) return p->outer ? tq_place_self(f, p->outer) : NULL;
    /* A local function's defaults can capture the self around it. A member's have no receiver. */
    if (p->is_default) return NULL;
    const Dcl *context = tq_member_context(p->owner);
    if (!context) return NULL;
    const Ty *self = dcl_self_type(f->cx, context);
    if (!ty_known(self)) return NULL;
    self = ty_reduce(f->cx, self, tq_place_sig(f, p));
    const Dcl *storage = p->owner->kind == DCL_ACCESSOR ? p->owner->parent : p->owner;
    bool is_static = ((p->owner->flags | storage->flags) & DCL_F_STATIC) != 0;
    return is_static ? ty_metatype(f->cx, self) : self;
}

static const TqPlace *resolved(TqFile *f, const TqPlace *place) {
    if (!place) return NULL;
    /* Records of places are ours; only this function fills them in. */
    TqPlace *p = (TqPlace *)(uintptr_t)place->body;
    if (p->resolved) return p;
    if (p->accessor && p->owner_ast && !tq_map_get(&f->locals, p->owner_ast)) {
        /* The type of the property may come from the body of this getter, which asks for `self` here. So it is worked out
         * before this place counts as resolved: later the body would get no answer, and keep that. */
        const Dcl *property = decl_with_sub(f, p->owner_ast, p->sub);
        if (property) (void)dcl_type(f->cx, property);
        if (p->resolved) return p;
    }
    p->resolved = true;
    p->owner = owner_of(f, p);
    p->why = f->why;
    if (p->owner && !dcl_sig(f->cx, p->owner, &p->sig)) {
        p->owner = tq_unknown_dcl(f, p->owner, "the signature of a declaration is not known");
        p->why = f->why;
    }
    p->self_type = self_of(f, p);
    return p;
}

const Dcl *tq_place_owner(TqFile *f, const TqPlace *place) {
    const TqPlace *p = resolved(f, place);
    if (!p) return dcl_this_module(f->cx);
    return p->owner ? p->owner : TQ_UNKNOWN(f, p->why ? p->why : "the declaration around it is not known");
}

const GenSig *tq_place_sig(TqFile *f, const TqPlace *place) {
    const TqPlace *p = resolved(f, place);
    return p ? p->sig : NULL;
}

const Ty *tq_place_self(TqFile *f, const TqPlace *place) {
    const TqPlace *p = resolved(f, place);
    return p && p->self_type ? p->self_type : TQ_UNKNOWN(f, "self has no known type here");
}

/* Inside `repeat x` a parameter pack stands for its current element. */
const Ty *tq_of_element(TqFile *f, const Ty *t, const TqPlace *place) {
    if (!t || !(t->flags & TY_HAS_PACK) || !ty_first_pack(t)) return t;
    if (!place || !place->in_repeat) return TQ_UNKNOWN(f, "a parameter pack outside of `repeat`");
    t = ty_pack_round(f->cx, t, place->in_repeat - 1, tq_place_sig(f, place));
    return ty_known(t) ? t : TQ_UNKNOWN(f, "the type of one element of a parameter pack is not known");
}

const Ty *tq_resolve(TqFile *f, const AstType *t, const TqPlace *place) { return tq_resolve_open(f, t, place, NULL); }

const Ty *tq_resolve_open(TqFile *f, const AstType *t, const TqPlace *place, bool *left_out) {
    const Dcl *owner = tq_place_owner(f, place);
    const Ty *ty = owner ? dcl_resolve_open(f->cx, t, owner, left_out) : NULL;
    if (!owner) return TQ_UNKNOWN(f, "the declaration around a written type is not known");
    if (left_out && *left_out) return NULL;
    return ty_known(ty) ? tq_of_element(f, ty, place) : tq_unknown_dcl(f, owner, "a written type is not known");
}

const Ty *tq_resolve_param(TqFile *f, const AstType *t, const TqPlace *place, TyParam *out, bool *left_out) {
    const Dcl *owner = tq_place_owner(f, place);
    if (!owner) return TQ_UNKNOWN(f, "the declaration around a written type is not known");
    const Ty *ty = dcl_resolve_param(f->cx, t, owner, out, left_out);
    if (left_out && *left_out) return out->type = NULL;
    return out->type = ty_known(ty) ? tq_of_element(f, ty, place) : tq_unknown_dcl(f, owner, "a written type is not known");
}

/* ---- Types ---- */

typedef struct Conv {
    TqFile *f;
    OneCx *cx;
    const TqPlace *place;
    const GenSig *sig;
    bool exact_exist; /* a metatype or a contextual key path root distinguishes a protocol from Self */
} Conv;

static const Dcl *find_assoc(Conv *c, const Ty *base, StrView name);
static const Ty *convert(Conv *c, const TcType *t);

static const Ty *known_type(Conv *c, DclKnown which, const Ty *const *args, uint32_t count) {
    const Dcl *d = dcl_known(c->cx, which);
    return d ? ty_nominal(c->cx, d, args, count) : TQ_UNKNOWN(c->f, "a type of the standard library is missing");
}

static bool prim_decl(TcPrimKind prim, DclKnown *out) {
    static const DclKnown known[] = {
        [TC_PRIM_NEVER] = DCL_K_NEVER, [TC_PRIM_BOOL] = DCL_K_BOOL, [TC_PRIM_INT] = DCL_K_INT,
        [TC_PRIM_INT8] = DCL_K_INT8, [TC_PRIM_INT16] = DCL_K_INT16, [TC_PRIM_INT32] = DCL_K_INT32,
        [TC_PRIM_INT64] = DCL_K_INT64, [TC_PRIM_UINT] = DCL_K_UINT, [TC_PRIM_UINT8] = DCL_K_UINT8,
        [TC_PRIM_UINT16] = DCL_K_UINT16, [TC_PRIM_UINT32] = DCL_K_UINT32, [TC_PRIM_UINT64] = DCL_K_UINT64,
        [TC_PRIM_DOUBLE] = DCL_K_DOUBLE, [TC_PRIM_FLOAT] = DCL_K_FLOAT, [TC_PRIM_CGFLOAT] = DCL_K_CGFLOAT,
        [TC_PRIM_STRING] = DCL_K_STRING, [TC_PRIM_CHARACTER] = DCL_K_CHARACTER,
        [TC_PRIM_SUBSTRING] = DCL_K_SUBSTRING, [TC_PRIM_STATIC_STRING] = DCL_K_STATIC_STRING};
    if (prim == TC_PRIM_VOID || (size_t)prim >= sizeof known / sizeof *known) return false;
    *out = known[prim];
    return true;
}

/* The declaration of a type the checker names at `place`, NULL: anywhere in the current file. Its number there is `index`. */
static const Dcl *type_decl(TqFile *f, const TqPlace *place, StrView module, StrView path, uint32_t index) {
    const AstDecl *local = tc_type_in_body(f->mod->tc, index);
    if (local) return tq_source_decl(f, local, path);
    if (!path.len) return TQ_UNKNOWN(f, "a type without a name");
    const char *name = one_printf(f->cx->scratch, "%.*s", (int)path.len, path.ptr);
    if (!sv_eq_cstr(module, SOURCE_MODULE)) {
        if (!module.len) return TQ_UNKNOWN(f, one_printf(f->cx->arena, "the module of a type is not known: %s", name));
        const char *in = one_printf(f->cx->scratch, "%.*s", (int)module.len, module.ptr);
        const Dcl *d = dcl_find_type(f->cx, in, name);
        /* A type that no code here can name is called Module.Name: typecheck_module.c. */
        if (!d && path.len > module.len + 1 && name[module.len] == '.' && !strncmp(name, in, module.len))
            d = dcl_find_type(f->cx, in, name + module.len + 1);
        return d ? d : TQ_UNKNOWN(f, one_printf(f->cx->arena, "a library type was not found: %s in %s", name, in));
    }
    const Dcl *d = dcl_find_type(f->cx, f->mod->name, name);
    /* Several files can each have a private type of that name: it is the one that the code here sees. */
    if (!d) d = dcl_find_type_seen(f->cx, name, tq_place_owner(f, place));
    /* Dotted type paths spanning 3+ modules (A in M1, B added by M2, C added by M3). */
    if (!d && strchr(name, '.')) {
        const Dcl *owner = tq_place_owner(f, place);
        uint32_t file = owner && owner->file != UINT32_MAX ? owner->file : f->cx->file;
        if (file != UINT32_MAX) {
            const char *part = name;
            size_t n = strcspn(part, ".");
            DclList top;
            const Dcl *cur = NULL;
            if (dcl_top_named(f->cx, file, sv_make(part, (uint32_t)n), &top)) {
                for (uint32_t i = 0; i < top.count; i++) {
                    const Dcl *c = top.items[i];
                    if (!dcl_is_type(c) && c->kind != DCL_PROTOCOL && c->kind != DCL_TYPEALIAS) continue;
                    if (cur && cur != c) {
                        cur = NULL;
                        break;
                    }
                    cur = c;
                }
            }
            part += n;
            while (cur && *part == '.') {
                part++;
                if (cur->kind == DCL_TYPEALIAS) {
                    const Ty *aliased = dcl_type(f->cx, cur);
                    cur = ty_is(aliased, TY_NOMINAL) ? ty_decl(aliased) : NULL;
                    if (!cur) break;
                }
                n = strcspn(part, ".");
                if (!n) {
                    cur = NULL;
                    break;
                }
                DclList members;
                if (!dcl_lookup(f->cx, cur, sv_make(part, (uint32_t)n), &members)) {
                    cur = NULL;
                    break;
                }
                const Dcl *next = NULL;
                for (uint32_t i = 0; i < members.count; i++) {
                    const Dcl *c = members.items[i];
                    if (!dcl_is_type(c) && c->kind != DCL_PROTOCOL && c->kind != DCL_TYPEALIAS) continue;
                    if (c->access <= DCL_FILEPRIVATE && c->file != file) continue;
                    if (next && next != c) {
                        next = NULL;
                        break;
                    }
                    next = c;
                }
                cur = next;
                part += n;
            }
            d = cur;
        }
    }
    return d ? d : TQ_UNKNOWN(f, "a type of the module was not found");
}

static bool in_protocol(const Dcl *owner) {
    for (const Dcl *d = owner; d; d = d->parent)
        if (d->kind == DCL_PROTOCOL) return true;
    return false;
}

static const Ty *convert_self(Conv *c) {
    /* Like the receiver, Self inside local functions and closures belongs to the enclosing member. */
    const TqPlace *p = resolved(c->f, c->place);
    while (p && uses_outer_self(c->f, p)) p = resolved(c->f, p->outer);
    const Dcl *owner = tq_place_owner(c->f, p);
    const Dcl *nominal = owner ? dcl_nominal(c->cx, owner) : NULL;
    if (!nominal) return TQ_UNKNOWN(c->f, "Self outside of a type");
    if (nominal->kind == DCL_PROTOCOL) return ty_param(c->cx, 0, 0, false);
    const Ty *self = tq_place_self(c->f, c->place);
    if (ty_is(self, TY_METATYPE)) self = self->as.inner;
    if (!self) return NULL;
    return nominal->kind == DCL_CLASS ? (self->kind == TY_SELF ? self : ty_dynamic_self(c->cx, self)) : self;
}

/* `any ~Copyable`, alone. 0: something else is written, or the checker does not say what. */
static uint32_t only_inverses(uint32_t part_count, uint8_t exist) {
    const uint32_t marks = TC_EXIST_SUPPRESSED | TC_EXIST_NOT_COPYABLE | TC_EXIST_NOT_ESCAPABLE | TC_EXIST_ITSELF;
    if (part_count || (exist & ~marks)) return 0;
    return (exist & TC_EXIST_NOT_COPYABLE ? TY_NOT_COPYABLE : 0u) | (exist & TC_EXIST_NOT_ESCAPABLE ? TY_NOT_ESCAPABLE : 0u);
}

static const Ty *existential(Conv *c, const TcType *const *parts, uint32_t count, uint8_t exist) {
    const uint32_t inverses = only_inverses(count, exist);
    if (inverses) return ty_exist_inverse(c->cx, inverses);
    if (exist & (TC_EXIST_OTHER_MARKER | TC_EXIST_SUPPRESSED))
        return TQ_UNKNOWN(c->f, "an existential with a marker that the checker does not name");
    const Dcl **protos = ONE_NEW_N(c->cx->scratch, const Dcl *, count + 1);
    const Ty *superclass = NULL;
    ONE_VEC(GenReq) reqs = {0};
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const TcType *part = tc_resolve(c->f->mod->tc, (TcType *)(uintptr_t)parts[i]);
        if (part->kind != TC_TY_NOMINAL) return TQ_UNKNOWN(c->f, "part of a composition");
        const Dcl *d = type_decl(c->f, c->place, part->as.nominal.module, part->as.nominal.name, part->as.nominal.type_def_idx);
        if (!d) return NULL;
        if (d->kind == DCL_PROTOCOL) {
            for (uint32_t k = 0; k < part->as.nominal.type_arg_count; ++k) {
                const Ty *arg = convert(c, part->as.nominal.type_args[k]);
                GenReq req;
                if (!arg) return NULL;
                if (!dcl_primary_req(c->cx, d, k, arg, &req))
                    return TQ_UNKNOWN(c->f, "the type arguments of a protocol are not known");
                *ONE_PUSH(c->cx->scratch, &reqs) = req;
            }
            protos[n++] = d;
        } else {
            superclass = convert(c, part);
            if (!superclass) return NULL;
        }
    }
    if (exist & TC_EXIST_SENDABLE) {
        const Dcl *sendable = dcl_known(c->cx, DCL_K_SENDABLE);
        if (!sendable) return TQ_UNKNOWN(c->f, "a type of the standard library is missing");
        bool there = false;
        for (uint32_t i = 0; i < n; ++i) there |= protos[i] == sendable;
        if (!there) protos[n++] = sendable;
    }
    return ty_exist(c->cx, protos, n, superclass, (exist & TC_EXIST_ANY_OBJECT) != 0, reqs.items, reqs.count);
}

/* Those of a library are entered when one is used. */
static const TqOpaque *place_of_opaque(TqFile *f, const TcOpaque *o) {
    const TqOpaque *at = o->syntax ? tq_map_get(&f->mod->opaques, o->syntax) : NULL;
    const AstDecl *d = o->decl;
    if (at || !o->syntax || !d) return at;
    if (d->kind == DECL_FUNC || d->kind == DECL_SUBSCRIPT) tq_note_result(f->mod, d, 0, d->as.func_decl.ret_type);
    if ((d->kind == DECL_VAR || d->kind == DECL_LET) && d->as.var_decl.binding_count == 1)
        tq_note_result(f->mod, d, 0, d->as.var_decl.bindings[0].type);
    return tq_map_get(&f->mod->opaques, o->syntax);
}

/* The arguments of the declaration that the `some` belongs to. */
static const Substs *opaque_substs(Conv *c, const Dcl *owner, const TcOpaque *o, const GenSig *sig) {
    const Dcl *nominal = dcl_nominal(c->cx, owner);
    const bool in_protocol = nominal && nominal->kind == DCL_PROTOCOL;
    const Ty **types = ONE_NEW_N(c->cx->scratch, const Ty *, sig->param_count + 1);
    for (uint32_t i = 0; i < o->arg_count; ++i) {
        const TcType *param = o->place->args[i];
        uint32_t at = 0;
        if (param->kind == TC_TY_GEN_PARAM) {
            const TcGenPlace place = tc_gen_place(c->f->mod->tc, param);
            const uint32_t depth = place.depth + in_protocol;
            if (place.kind != TC_GEN_PARAM_PLACE || depth >= sig->depth_count || place.index >= sig->depth_counts[depth]) continue;
            for (uint32_t d = 0; d < depth; ++d) at += sig->depth_counts[d];
            at += place.index;
        }
        const Ty *arg = types[at] ? NULL : convert(c, o->args[i]);
        if (!arg) return types[at] ? TQ_UNKNOWN(c->f, "two arguments for one parameter of an opaque type") : NULL;
        if (sig->params[at].is_pack && !ty_is(arg, TY_PACK)) {
            arg = ty_pack_expansion(c->cx, arg);
            arg = ty_pack(c->cx, &arg, 1);
        }
        types[at] = arg;
    }
    for (uint32_t i = 0; i < sig->param_count; ++i)
        if (!types[i]) return TQ_UNKNOWN(c->f, "an argument of an opaque type is not known");
    const Substs *subs = ty_substs(c->cx, sig, types, c->sig);
    return subs ? subs : TQ_UNKNOWN(c->f, "a conformance that an opaque type needs is not known");
}

static const Ty *convert_opaque(Conv *c, const TcOpaque *o) {
    if (o->base) {
        const Ty *base = convert(c, o->base);
        const Dcl *assoc = base ? find_assoc(c, base, o->member) : NULL;
        if (!base) return NULL;
        return assoc ? ty_assoc(c->cx, base, assoc, c->sig) : TQ_UNKNOWN(c->f, "a member type of an opaque type was not found");
    }
    const TqOpaque *at = place_of_opaque(c->f, o);
    if (!at) return TQ_UNKNOWN(c->f, "an opaque type of a library");
    const Ty *local = tq_local_opaque(c->f, at);
    if (local) return local;
    const Dcl *owner = decl_with_sub(c->f, at->decl, at->sub);
    const GenSig *sig = NULL;
    if (!owner || !dcl_sig(c->cx, owner, &sig)) return NULL;
    if (!at->in_params) {
        const Substs *subs = sig ? opaque_substs(c, owner, o, sig) : NULL;
        return sig && !subs ? NULL : ty_opaque(c->cx, owner, at->index, subs);
    }
    /* Outside of its function a parameter type means nothing. */
    if (owner != tq_place_owner(c->f, c->place) || !sig || !sig->depth_count)
        return TQ_UNKNOWN(c->f, "the opaque parameter type of another function");
    uint32_t written = at->decl->kind == DECL_FUNC || at->decl->kind == DECL_INIT || at->decl->kind == DECL_SUBSCRIPT
                           ? at->decl->as.func_decl.generics.param_count : 0;
    return ty_param(c->cx, sig->depth_count - 1, written + at->index, false);
}

/* A value parameter takes numbers and other value parameters, every other one takes neither. */
static bool is_value_argument(const GenSig *sig, uint32_t at, const Ty *arg) {
    return sig->params[at].is_value == (arg->kind == TY_INTEGER) || arg->kind == TY_PARAM;
}

static const Ty *convert_nominal(Conv *c, const TcType *t, bool exact_exist) {
    /* The checker calls a number by its text, without a module. */
    if (!t->as.nominal.module.len && t->as.nominal.type_def_idx == UINT32_MAX) {
        const Ty *number = ty_number(c->cx, t->as.nominal.name);
        if (number) return number;
    }
    if (t->opaque) return convert_opaque(c, t->opaque);
    if (sv_eq_cstr(t->as.nominal.name, "Self")) return convert_self(c);
    uint32_t parts = 0;
    const TcType *const *composed = tc_composition_parts(c->f->mod->tc, t, &parts);
    if (parts) return existential(c, composed, parts, t->exist);
    if (sv_eq_cstr(t->as.nominal.module, "Builtin"))
        return ty_builtin(c->cx, one_printf(c->cx->scratch, "%.*s", (int)t->as.nominal.name.len, t->as.nominal.name.ptr));
    const Dcl *d = type_decl(c->f, c->place, t->as.nominal.module, t->as.nominal.name, t->as.nominal.type_def_idx);
    if (!d) return NULL;
    if (d->kind == DCL_PROTOCOL) {
        const bool surely_exist = exact_exist || t->as.nominal.type_arg_count > 0 ||
                                  (t->exist & (TC_EXIST_SENDABLE | TC_EXIST_ANY_OBJECT | TC_EXIST_EXPLICIT));
        if (!surely_exist) {
            const Dcl *owner = tq_place_owner(c->f, c->place);
            const Dcl *around = owner ? dcl_nominal(c->cx, owner) : NULL;
            if (around == d || (!around && in_protocol(owner)))
                return TQ_UNKNOWN(c->f, "the checker does not tell Self from the existential here");
        }
        return existential(c, &t, 1, t->exist);
    }
    uint32_t count = t->as.nominal.type_arg_count;
    if (d->kind == DCL_TYPEALIAS) {
        const Ty *aliased = count ? NULL : dcl_type(c->cx, d);
        return ty_known(aliased) ? aliased : TQ_UNKNOWN(c->f, "an alias with type arguments");
    }
    if (!dcl_is_type(d)) return TQ_UNKNOWN(c->f, "a name that is no type");
    const GenSig *sig = NULL;
    if (!dcl_sig(c->cx, d, &sig)) return TQ_UNKNOWN(c->f, "the parameters of a generic type are not known");
    if (count != (sig ? sig->param_count : 0)) return TQ_UNKNOWN(c->f, "type arguments are missing");
    const Ty **args = ONE_NEW_N(c->cx->scratch, const Ty *, count + 1);
    for (uint32_t i = 0; i < count; ++i) {
        if (!(args[i] = convert(c, t->as.nominal.type_args[i]))) return NULL;
        if (!is_value_argument(sig, i, args[i])) return TQ_UNKNOWN(c->f, "a value argument");
        if (sig->params[i].is_pack != (args[i]->kind == TY_PACK)) return TQ_UNKNOWN(c->f, "a pack argument");
    }
    const Ty *type = ty_nominal(c->cx, d, args, count);
    if (!t->as.nominal.sendable_keypath) return type;
    const Dcl *sendable = dcl_known(c->cx, DCL_K_SENDABLE);
    return sendable ? ty_exist(c->cx, &sendable, 1, type, false, NULL, 0) : TQ_UNKNOWN(c->f, "a type of the standard library is missing");
}

static int compare_names(StrView a, StrView b) {
    const uint32_t n = a.len < b.len ? a.len : b.len;
    const int order = n ? memcmp(a.ptr, b.ptr, n) : 0;
    return order ? order : a.len < b.len ? -1 : a.len > b.len;
}

static int compare_protocols(const Dcl *a, const Dcl *b) {
    const int order = compare_names(dcl_module_of(a)->name, dcl_module_of(b)->name);
    return order ? order : compare_names(a->name, b->name);
}

/* The anchor associated type `name` of a dependent type: declared by an inherited protocol that does not itself inherit
 * it (matching dcl_assoc_named), or by `proto` if none of its ancestors declare it. */
static const Dcl *assoc_in_proto_seen(OneCx *cx, const Dcl *proto, StrView name, TqDcls *seen, uint32_t depth) {
    for (uint32_t i = 0; i < seen->count; ++i)
        if (seen->items[i] == proto) return NULL;
    *ONE_PUSH(cx->scratch, seen) = proto;
    const GenSig *sig = depth < 32 ? dcl_req_sig(cx, proto) : NULL;
    const Dcl *best = NULL;
    for (uint32_t i = 0; sig && i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS || r->subject->kind != TY_PARAM || r->proto == proto) continue;
        const Dcl *d = assoc_in_proto_seen(cx, r->proto, name, seen, depth + 1);
        if (d && (!best || compare_protocols(d->parent, best->parent) < 0)) best = d;
    }
    if (best) return best;
    DclList found = {0};
    if (dcl_lookup(cx, proto, name, &found))
        for (uint32_t i = 0; i < found.count; ++i)
            if (found.items[i]->kind == DCL_ASSOC && found.items[i]->parent == proto) return found.items[i];
    return NULL;
}

static const Dcl *assoc_in_proto(OneCx *cx, const Dcl *proto, StrView name, uint32_t depth) {
    TqDcls seen = {0};
    return assoc_in_proto_seen(cx, proto, name, &seen, depth);
}

static const Ty *rebase_suffix(OneCx *cx, const Ty *subject, const Ty *prefix, const Ty *new_root) {
    if (subject == prefix) return new_root;
    if (subject->kind != TY_ASSOC) return NULL;
    const Ty *base = rebase_suffix(cx, subject->as.assoc.base, prefix, new_root);
    return base ? ty_assoc(cx, base, subject->as.assoc.assoc, NULL) : NULL;
}

static void push_unique_ty(const Ty **list, uint32_t *count, uint32_t cap, const Ty *t) {
    if (!t || !ty_known(t) || *count >= cap) return;
    for (uint32_t i = 0; i < *count; ++i)
        if (list[i] == t) return;
    list[(*count)++] = t;
}

typedef struct AssocSigPair {
    const GenSig *sig;
    const Ty *subject;
} AssocSigPair;

typedef struct AssocSigSeen {
    AssocSigPair *items;
    uint32_t count, cap;
    AssocSigPair inline_items[128];
} AssocSigSeen;

static bool assoc_sig_visit(OneCx *cx, AssocSigSeen *seen, const GenSig *sig, const Ty *subject) {
    for (uint32_t i = 0; i < seen->count; ++i)
        if (seen->items[i].sig == sig && seen->items[i].subject == subject) return false;
    if (seen->count == seen->cap) {
        uint32_t ncap = seen->cap ? seen->cap * 2u : 128u;
        AssocSigPair *grown = ONE_NEW_N(cx->scratch, AssocSigPair, ncap);
        if (seen->count) memcpy(grown, seen->items, seen->count * sizeof(*grown));
        seen->items = grown;
        seen->cap = ncap;
    }
    seen->items[seen->count++] = (AssocSigPair){sig, subject};
    return true;
}

static const Dcl *assoc_in_sig_seen(OneCx *cx, const GenSig *sig, const Ty *subject, StrView name,
                                    AssocSigSeen *seen, uint32_t depth) {
    if (!sig || !subject || depth >= 16 || !assoc_sig_visit(cx, seen, sig, subject)) return NULL;
    const Ty *work[32];
    uint32_t count = 0;
    push_unique_ty(work, &count, 32, subject);
    push_unique_ty(work, &count, 32, ty_reduce(cx, subject, sig));
    const Ty *self = ty_param(cx, 0, 0, false);
    for (uint32_t w = 0; w < count; ++w) {
        const Ty *cur = work[w];
        for (uint32_t i = 0; i < sig->req_count; ++i) {
            const GenReq *r = &sig->reqs[i];
            if (r->kind != GEN_CONFORMS || r->subject != cur) continue;
            const Dcl *d = assoc_in_proto(cx, r->proto, name, 0);
            if (d) return d;
        }
        if (cur->kind == TY_ASSOC) {
            for (uint32_t i = 0; i < sig->req_count; ++i) {
                const GenReq *r = &sig->reqs[i];
                if (r->kind != GEN_CONFORMS || r->subject == cur) continue;
                const Ty *rel = rebase_suffix(cx, cur, r->subject, self);
                if (!rel) continue;
                const GenSig *psig = dcl_req_sig(cx, r->proto);
                if (psig == sig && rel == cur) continue;
                const Dcl *d = assoc_in_sig_seen(cx, psig, rel, name, seen, depth + 1);
                if (d) return d;
            }
        }
        for (uint32_t i = 0; i < sig->req_count; ++i) {
            const GenReq *r = &sig->reqs[i];
            if (r->kind != GEN_SAME_TYPE || !r->type || (r->type->kind != TY_PARAM && r->type->kind != TY_ASSOC)) continue;
            const Ty *alt = rebase_suffix(cx, cur, r->subject, r->type);
            if (!alt) alt = rebase_suffix(cx, cur, r->type, r->subject);
            if (alt && alt != cur) {
                push_unique_ty(work, &count, 32, alt);
                push_unique_ty(work, &count, 32, ty_reduce(cx, alt, sig));
            }
        }
    }
    return NULL;
}

static const Dcl *assoc_in_sig(OneCx *cx, const GenSig *sig, const Ty *subject, StrView name, uint32_t depth) {
    AssocSigSeen seen = {.cap = 128u};
    seen.items = seen.inline_items;
    return assoc_in_sig_seen(cx, sig, subject, name, &seen, depth);
}

static const Dcl *find_assoc(Conv *c, const Ty *base, StrView name) {
    const GenSig *sig = c->sig;
    const Ty *subject = base;
    if (base->kind == TY_OPAQUE) {              /* what it is bound to stands behind the parameters of its declaration */
        sig = dcl_opaque_sig(c->cx, base->as.opaque.owner);
        subject = sig && sig->depth_count ? ty_param(c->cx, sig->depth_count - 1, base->as.opaque.index, false) : NULL;
    }
    if ((base->kind == TY_PARAM || base->kind == TY_OPAQUE) && !sig) return NULL;
    const Dcl *found = assoc_in_sig(c->cx, sig, subject, name, 0);
    if (found) return found;
    if (base->kind != TY_ASSOC) return NULL;
    /* `T.Iterator.Element`: promised by the protocol that declares Iterator. */
    const GenSig *own = dcl_req_sig(c->cx, dcl_nominal(c->cx, base->as.assoc.assoc));
    for (uint32_t i = 0; own && i < own->req_count; ++i) {
        const GenReq *r = &own->reqs[i];
        if (r->kind != GEN_CONFORMS || r->subject->kind != TY_ASSOC ||
            r->subject->as.assoc.assoc != base->as.assoc.assoc)
            continue;
        const Dcl *d = assoc_in_proto(c->cx, r->proto, name, 0);
        if (d) return d;
    }
    if (own) {
        const Ty *self_assoc = ty_assoc(c->cx, ty_param(c->cx, 0, 0, false), base->as.assoc.assoc, NULL);
        return assoc_in_sig(c->cx, own, self_assoc, name, 0);
    }
    return NULL;
}

/* Whether the checker means that parameter by `name`. It calls the one of `some P` in a parameter "some P"; those have no
 * name here and come after the written ones. */
static bool is_param(Conv *c, const Dcl *owner, uint32_t depth, uint32_t index, StrView name) {
    const StrView known = dcl_generic_name(c->cx, owner, depth, index);
    return known.len ? sv_eq(known, name) : name.len > 5 && !memcmp(name.ptr, "some ", 5);
}

static const Dcl *enclosing_nominal(OneCx *cx, const Dcl *d) {
    while (d && dcl_is_local(d) && !dcl_is_type(d) && d->kind != DCL_PROTOCOL) d = d->parent;
    return d ? dcl_nominal(cx, d) : NULL;
}

static const Ty *convert_param(Conv *c, const TcType *t) {
    TcGenPlace at = tc_gen_place(c->f->mod->tc, t);
    if (at.kind == TC_GEN_NO_PLACE) return TQ_UNKNOWN(c->f, "a generic parameter without a place");
    const Dcl *owner = tq_place_owner(c->f, c->place);
    if (!owner) return NULL;
    if (at.kind == TC_GEN_PARAM_PLACE) {
        /* The checker does not count the Self of a protocol as a level. */
        const Dcl *nominal = enclosing_nominal(c->cx, owner);
        uint32_t depth = at.depth + (nominal && nominal->kind == DCL_PROTOCOL ? 1 : 0);
        if (!c->sig || depth >= c->sig->depth_count || at.index >= c->sig->depth_counts[depth] ||
            !is_param(c, owner, depth, at.index, t->as.gen_param.name))
            return TQ_UNKNOWN(c->f, one_printf(c->cx->arena, "a generic parameter that does not belong here: %.*s at %u,%u of %.*s", (int)t->as.gen_param.name.len, t->as.gen_param.name.ptr, depth, at.index, (int)owner->name.len, owner->name.ptr));
        return ty_param(c->cx, depth, at.index, at.is_pack);
    }
    const Ty *base = at.base ? convert(c, at.base) : ty_param(c->cx, 0, 0, false);
    if (!base) return NULL;
    const Dcl *assoc = at.decl ? tq_source_decl(c->f, at.decl, at.member) : NULL;
    if (!assoc) assoc = find_assoc(c, base, at.member);
    if (assoc && assoc->kind == DCL_ASSOC && assoc->parent && assoc->parent->kind == DCL_PROTOCOL) {
        const Dcl *anchor = assoc_in_proto(c->cx, assoc->parent, at.member, 0);
        if (anchor) assoc = anchor;
    }
    return assoc && assoc->kind == DCL_ASSOC ? ty_assoc(c->cx, base, assoc, c->sig)
                                             : TQ_UNKNOWN(c->f, "an associated type was not found");
}

static const Ty *convert_tuple(Conv *c, const TcType *t) {
    if (t->exist == TC_PACK_REPEAT) {
        const Ty *pattern = convert(c, t->as.tuple.elems[0].type);
        return pattern ? ty_pack_expansion(c->cx, pattern) : NULL;
    }
    if (t->exist == TC_PACK_VALUE) {
        const Ty **types = ONE_NEW_N(c->cx->scratch, const Ty *, t->as.tuple.count + 1);
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            if (!(types[i] = convert(c, t->as.tuple.elems[i].type))) return NULL;
        return ty_pack(c->cx, types, t->as.tuple.count);
    }
    TyElem *elems = ONE_NEW_N(c->cx->scratch, TyElem, t->as.tuple.count + 1);
    for (uint32_t i = 0; i < t->as.tuple.count; ++i) {
        elems[i].label = t->as.tuple.elems[i].label;
        if (sv_eq_cstr(elems[i].label, "_")) elems[i].label = sv_empty();
        if (!(elems[i].type = convert(c, t->as.tuple.elems[i].type))) return NULL;
    }
    return ty_tuple(c->cx, elems, t->as.tuple.count);
}

static const Ty *convert_unary(Conv *c, const TcType *t, DclKnown which) {
    const Ty *inner = convert(c, t->as.inner);
    return inner ? known_type(c, which, &inner, 1) : NULL;
}

/* A plain `throws` throws any Error. */
static const Ty *convert_thrown(Conv *c, const TcType *t) {
    if (t->as.func.thrown) return convert(c, t->as.func.thrown);
    const Dcl *error = dcl_known(c->cx, DCL_K_ERROR);
    return error ? ty_exist(c->cx, &error, 1, NULL, false, NULL, 0)
                 : TQ_UNKNOWN(c->f, "a type of the standard library is missing");
}

static bool convert_func_param(Conv *c, const TcFuncParam *p, TyParam *out) {
    static const TyOwn owns[] = {[TC_OWN_DEFAULT] = TY_OWN_DEFAULT, [TC_OWN_BORROWING] = TY_OWN_BORROWING,
                                 [TC_OWN_CONSUMING] = TY_OWN_CONSUMING, [TC_OWN_INOUT] = TY_OWN_INOUT};
    const Ty *type = convert(c, p->type);
    if (!type) return false;
    if (ty_is(type, TY_FUNC) && p->facts.noescape && !p->is_inout) {
        TyFunc f = type->as.func;
        f.escaping = false;
        type = ty_func(c->cx, &f);
    }
    *out = (TyParam){.type = type, .own = p->is_inout ? TY_OWN_INOUT : owns[p->facts.own], .isolated = p->facts.isolated,
                     .autoclosure = p->facts.autoclosure, .sending = p->facts.sending};
    if (out->own == TY_OWN_BORROWING && p->facts.fixed) out->own = TY_OWN_SHARED;
    return true;
}

static bool convert_isolation(Conv *c, const TcType *t, TyFunc *f) {
    const bool by_actor = t->as.func.is_main_actor || t->as.func.global_actor;
    if (t->as.func.is_main_actor) {
        f->global_actor = known_type(c, DCL_K_MAIN_ACTOR, NULL, 0);
    } else if (t->as.func.global_actor) {
        f->global_actor = convert(c, t->as.func.global_actor);
    }
    if (by_actor && !f->global_actor) return false;
    f->iso = by_actor ? TY_ISO_GLOBAL_ACTOR : t->as.func.is_isolated_any ? TY_ISO_ERASED
           : f->async && t->as.func.is_caller_isolated ? TY_ISO_CALLER : TY_ISO_NONE;
    dcl_func_defaults(c->f->mod->options, f);
    for (uint32_t i = 0; !by_actor && !t->as.func.is_isolated_any && i < f->param_count; ++i)
        if (f->params[i].isolated) f->iso = TY_ISO_PARAM;
    return true;
}

/* Only a type that stands somewhere in a source has all its words: what the checker puts together for a closure or for
 * the name of a function says nothing of @Sendable, for one. */
static const Ty *convert_func(Conv *c, const TcType *t, bool is_closure) {
    static const TyRep reps[] = {[TC_CONVENTION_SWIFT] = TY_REP_THICK, [TC_CONVENTION_THIN] = TY_REP_THIN,
                                 [TC_CONVENTION_C] = TY_REP_C, [TC_CONVENTION_BLOCK] = TY_REP_BLOCK};
    if (!t->as.func.is_written && !is_closure)
        return TQ_UNKNOWN(c->f, "a function type that the checker put together: its isolation and @Sendable are not said");
    const uint32_t count = t->as.func.param_count;
    TyParam *params = ONE_NEW_N(c->cx->scratch, TyParam, count + 1);
    for (uint32_t i = 0; i < count; ++i)
        if (!convert_func_param(c, &t->as.func.params[i], &params[i])) return NULL;
    TyFunc f = {.params = params, .param_count = count, .async = t->as.func.is_async, .sendable = t->as.func.is_sendable,
                .escaping = true, .sending_result = t->as.func.sending_result, .rep = reps[t->as.func.convention]};
    if (!(f.result = convert(c, t->as.func.ret))) return NULL;
    if (t->as.func.is_throws && !(f.thrown = convert_thrown(c, t))) return NULL;
    return convert_isolation(c, t, &f) ? ty_func(c->cx, &f) : NULL;
}

static const Ty *convert(Conv *c, const TcType *t) {
    const bool exact_exist = c->exact_exist;
    c->exact_exist = false;
    if (!t) return TQ_UNKNOWN(c->f, "the checker recorded no type");
    t = tc_resolve(c->f->mod->tc, (TcType *)(uintptr_t)t);
    switch (t->kind) {
        case TC_TY_PRIM: {
            DclKnown which = DCL_K_INT;
            if (t->as.prim == TC_PRIM_VOID) return ty_void(c->cx);
            return prim_decl(t->as.prim, &which) ? known_type(c, which, NULL, 0) : NULL;
        }
        case TC_TY_NOMINAL: return convert_nominal(c, t, exact_exist);
        case TC_TY_OPTIONAL: return convert_unary(c, t, DCL_K_OPTIONAL);
        case TC_TY_ARRAY: return convert_unary(c, t, DCL_K_ARRAY);
        case TC_TY_SET: return convert_unary(c, t, DCL_K_SET);
        case TC_TY_DICT: {
            const Ty *args[2] = {convert(c, t->as.dict.key), NULL};
            args[1] = args[0] ? convert(c, t->as.dict.val) : NULL;
            return args[1] ? known_type(c, DCL_K_DICTIONARY, args, 2) : NULL;
        }
        case TC_TY_TUPLE: return convert_tuple(c, t);
        case TC_TY_METATYPE: {
            /* Inside a protocol or protocol extension, Self.Type is recorded under "Self",
             * so a protocol nominal directly inside a metatype is always the existential. */
            c->exact_exist = true;
            const Ty *inner = convert(c, t->as.inner);
            c->exact_exist = false;
            if (!inner) return NULL;
            return t->exist & TC_EXIST_ITSELF ? ty_metatype_exact(c->cx, inner) : ty_metatype(c->cx, inner);
        }
        case TC_TY_GEN_PARAM: return convert_param(c, t);
        case TC_TY_ANY:
            return t->opaque ? convert_opaque(c, t->opaque) : existential(c, NULL, 0, t->exist);
        case TC_TY_FUNC: return convert_func(c, t, false);
        case TC_TY_VAR: return TQ_UNKNOWN(c->f, "the checker did not decide a type");
        case TC_TY_ERROR: break;
    }
    return TQ_UNKNOWN(c->f, "the checker does not know a type");
}

/* The checker shares equal types, so most questions repeat. */
static TqConverted *converted_slot(const TqTypes *m, const TcType *type, const TqPlace *place, uint32_t in_repeat) {
    uint32_t i = (hash_pointer(type) ^ hash_pointer(place) * 31u ^ in_repeat * 0x9e3779b1u) & (m->cap - 1);
    for (;; i = (i + 1) & (m->cap - 1)) {
        TqConverted *c = &m->items[i];
        if (!c->type || (c->type == type && c->place == place && c->in_repeat == in_repeat)) return c;
    }
}

static void keep_converted(Arena *arena, TqTypes *m, TqConverted c) {
    if (m->count * 2 >= m->cap) {
        TqTypes old = *m;
        m->cap = old.cap ? old.cap * 2 : 64;
        m->items = ONE_NEW_N(arena, TqConverted, m->cap);
        for (uint32_t i = 0; i < old.cap; ++i) {
            const TqConverted *k = &old.items[i];
            if (k->type) *converted_slot(m, k->type, k->place, k->in_repeat) = *k;
        }
    }
    ++m->count;
    *converted_slot(m, c.type, c.place, c.in_repeat) = c;
}

/* Measured: a closure without attributes in a place that asks for no type is neither @Sendable nor on an actor. */
const Ty *tq_type_of_closure(TqFile *f, const TcType *t, const TqPlace *place) {
    t = t ? tc_resolve(f->mod->tc, (TcType *)(uintptr_t)t) : NULL;
    if (!t || t->kind != TC_TY_FUNC) return TQ_UNKNOWN(f, "the checker recorded no type for a closure");
    Conv c = {.f = f, .cx = f->cx, .place = place, .sig = tq_place_sig(f, place)};
    TcType plain = *t;
    plain.as.func.is_sendable = plain.as.func.is_main_actor = false;
    plain.as.func.global_actor = NULL;
    return convert_func(&c, &plain, true);
}

const Ty *tq_type_of(TqFile *f, const TcType *t, const TqPlace *place) {
    if (!t) return TQ_UNKNOWN(f, "the checker recorded no type");
    const TqPlace *body = place ? place->body : NULL;
    const uint32_t in_repeat = place ? place->in_repeat : 0;
    const TqConverted *known = f->converted.cap ? converted_slot(&f->converted, t, body, in_repeat) : NULL;
    if (known && known->type) return known->ty ? known->ty : TQ_UNKNOWN(f, known->why);
    Conv c = {.f = f, .cx = f->cx, .place = place, .sig = tq_place_sig(f, place)};
    const Ty *ty = convert(&c, t);
    if (ty) ty = ty_reduce(f->cx, ty, c.sig);
    if (ty && !ty_known(ty)) ty = TQ_UNKNOWN(f, "a type could not be made");
    ty = tq_of_element(f, ty, place);
    keep_converted(f->cx->arena, &f->converted, (TqConverted){t, body, in_repeat, ty, f->why});
    return ty;
}

/* A protocol name in its own extension can stand for Self. If the substituted function
 * parameter instead takes exactly that existential, use it without changing the shared cache. */
const Ty *tq_key_path_root(TqFile *f, const TcType *t, const TqPlace *place, const Ty *root) {
    if (ty_is(root, TY_EXIST) && t && tc_resolve(f->mod->tc, (TcType *)(uintptr_t)t)->kind == TC_TY_NOMINAL) {
        Conv c = {.f = f, .cx = f->cx, .place = place, .sig = tq_place_sig(f, place), .exact_exist = true};
        if (convert(&c, t) == root) return root;
    }
    return tq_type_of(f, t, place);
}

/* The declaration of the type that `written` names, whose arguments may be missing. An alias has parameters of its own. */
const Dcl *tq_named_type(TqFile *f, const TcType *t, StrView written) {
    if (!t) return TQ_UNKNOWN(f, "the checker recorded no type");
    t = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)t);
    if (t->kind == TC_TY_METATYPE) t = tc_resolve(f->mod->tc, t->as.inner);
    const Dcl *d = NULL;
    switch (t->kind) {
        case TC_TY_NOMINAL: d = type_decl(f, NULL, t->as.nominal.module, t->as.nominal.name, t->as.nominal.type_def_idx); break;
        case TC_TY_OPTIONAL: d = dcl_known(f->cx, DCL_K_OPTIONAL); break;
        case TC_TY_ARRAY: d = dcl_known(f->cx, DCL_K_ARRAY); break;
        case TC_TY_SET: d = dcl_known(f->cx, DCL_K_SET); break;
        case TC_TY_DICT: d = dcl_known(f->cx, DCL_K_DICTIONARY); break;
        default: return TQ_UNKNOWN(f, "a name that is no type");
    }
    if (!d) return NULL;
    return dcl_is_type(d) && sv_eq(d->name, written) ? d : TQ_UNKNOWN(f, "type arguments for an alias");
}

/* Is `t` the generic type `d` with its own parameters, at a place outside of it? Then nobody wrote the arguments. */
bool tq_is_unbound(TqFile *f, const TcType *t, const Dcl *d, const TqPlace *place) {
    for (const Dcl *o = tq_place_owner(f, place); o; o = o->parent)
        if (o == d || dcl_nominal(f->cx, o) == d) return false;
    t = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)t);
    if (t->kind == TC_TY_METATYPE) t = tc_resolve(f->mod->tc, t->as.inner);
    return tc_has_own_params(f->mod->tc, t);
}

/* ---- Comparing ---- */

static StrView last_part(StrView path) {
    uint32_t at = path.len;
    while (at && path.ptr[at - 1] != '.') --at;
    return sv_make(path.ptr + at, path.len - at);
}

static bool agrees_nominal(TqFile *f, const Ty *t, const TcType *tc) {
    StrView name = last_part(tc->as.nominal.name);
    if (t->kind == TY_EXIST || sv_eq_cstr(name, "Self")) return true;
    if (t->kind != TY_NOMINAL) return false;
    const Dcl *d = t->as.nominal.decl;
    if (!sv_eq(d->name, name)) {
        /* An alias, or a name that this file cannot look up, says nothing. */
        const Dcl *other = type_decl(f, NULL, tc->as.nominal.module, tc->as.nominal.name, tc->as.nominal.type_def_idx);
        return !other || !dcl_is_type(other) || other == d;
    }
    const AstDecl *local = tc_type_in_body(f->mod->tc, tc->as.nominal.type_def_idx);
    if (local && d->ast != local) return false;
    uint32_t count = tc->as.nominal.type_arg_count;
    if (count != t->as.nominal.arg_count) return true;
    for (uint32_t i = 0; i < count; ++i)
        if (!tq_agrees(f, t->as.nominal.args[i], tc->as.nominal.type_args[i])) return false;
    return true;
}

static bool agrees_generic(TqFile *f, const Ty *t, DclKnown which, const TcType *a, const TcType *b) {
    if (t->kind != TY_NOMINAL || t->as.nominal.decl != dcl_known(f->cx, which)) return false;
    return tq_agrees(f, t->as.nominal.args[0], a) && (!b || tq_agrees(f, t->as.nominal.args[1], b));
}

static bool agrees_func(TqFile *f, const Ty *t, const TcType *tc) {
    if (t->kind != TY_FUNC || t->as.func.param_count != tc->as.func.param_count) return false;
    for (uint32_t i = 0; i < tc->as.func.param_count; ++i)
        if (!tc->as.func.params[i].is_variadic && !tq_agrees(f, t->as.func.params[i].type, tc->as.func.params[i].type))
            return false;
    return tq_agrees(f, t->as.func.result, tc->as.func.ret);
}

/* `(repeat each T)` with one element is that element, and `()` without any. */
static bool may_collapse(const Ty *t) {
    if (t->kind != TY_TUPLE || !(t->flags & TY_HAS_PACK)) return false;
    uint32_t single = 0;
    for (uint32_t i = 0; i < t->as.tuple.count; ++i) single += t->as.tuple.elems[i].type->kind != TY_PACK_EXPANSION;
    return single < 2 && single < t->as.tuple.count;
}

/* `repeat each V` alone: what the name of a type has for its own pack, as V stands for itself elsewhere. */
static bool is_open_pack(TqFile *f, const TcType *tc) {
    const TcType *one = tc->as.tuple.count == 1 ? tc_resolve(f->mod->tc, tc->as.tuple.elems[0].type) : NULL;
    return one && one->kind == TC_TY_TUPLE && one->exist == TC_PACK_REPEAT
           && tc_resolve(f->mod->tc, one->as.tuple.elems[0].type)->kind == TC_TY_GEN_PARAM;
}

bool tq_agrees(TqFile *f, const Ty *t, const TcType *tc) {
    if (!t || !tc || may_collapse(t)) return true;
    tc = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc);
    if (t->kind == TY_PARAM || t->kind == TY_ASSOC || t->kind == TY_OPENED || t->kind == TY_OPAQUE ||
        t->kind == TY_SELF || t->kind == TY_UNKNOWN || t->kind == TY_PACK_EXPANSION || t->kind == TY_REF)
        return true;
    if (t->kind == TY_BUILTIN)
        return tc->kind == TC_TY_NOMINAL ? sv_eq_cstr(tc->as.nominal.module, "Builtin") && sv_eq(tc->as.nominal.name, t->as.builtin)
             : tc->kind == TC_TY_GEN_PARAM || tc->kind == TC_TY_VAR || tc->kind == TC_TY_ERROR;
    if (t->kind == TY_INTEGER)
        return tc->kind == TC_TY_NOMINAL ? ty_number(f->cx, tc->as.nominal.name) == t
             : tc->kind == TC_TY_GEN_PARAM || tc->kind == TC_TY_VAR || tc->kind == TC_TY_ERROR;
    switch (tc->kind) {
        case TC_TY_ERROR: case TC_TY_VAR: case TC_TY_GEN_PARAM: return true;
        case TC_TY_PRIM: {
            DclKnown which = DCL_K_INT;
            if (tc->as.prim == TC_PRIM_VOID) return ty_is_void(t);
            return prim_decl(tc->as.prim, &which) && t->kind == TY_NOMINAL
                   && t->as.nominal.decl == dcl_known(f->cx, which);
        }
        case TC_TY_NOMINAL: return tc->opaque || agrees_nominal(f, t, tc);
        case TC_TY_OPTIONAL: return agrees_generic(f, t, DCL_K_OPTIONAL, tc->as.inner, NULL);
        case TC_TY_ARRAY: return agrees_generic(f, t, DCL_K_ARRAY, tc->as.inner, NULL);
        case TC_TY_SET: return agrees_generic(f, t, DCL_K_SET, tc->as.inner, NULL);
        case TC_TY_DICT: return agrees_generic(f, t, DCL_K_DICTIONARY, tc->as.dict.key, tc->as.dict.val);
        case TC_TY_TUPLE:
            if (tc->exist == TC_PACK_VALUE && t->kind == TY_PACK) {
                if (is_open_pack(f, tc)) return true;
                if (t->as.pack.count != tc->as.tuple.count) return false;
                for (uint32_t i = 0; i < t->as.pack.count; ++i)
                    if (!tq_agrees(f, t->as.pack.elems[i], tc->as.tuple.elems[i].type)) return false;
                return true;
            }
            if (t->kind == TY_TUPLE && (t->flags & TY_HAS_PACK)) return true;
            if (t->kind != TY_TUPLE || t->as.tuple.count != tc->as.tuple.count) return false;
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (!tq_agrees(f, t->as.tuple.elems[i].type, tc->as.tuple.elems[i].type)) return false;
            return true;
        case TC_TY_FUNC: return agrees_func(f, t, tc);
        case TC_TY_METATYPE:
            return (t->kind == TY_METATYPE || t->kind == TY_EXIST_META) && tq_agrees(f, t->as.inner, tc->as.inner);
        case TC_TY_ANY: return tc->opaque || t->kind == TY_EXIST;
    }
    return true;
}

const Ty *tq_upcast(TqFile *f, const Ty *t, const Dcl *owner, const GenSig *in) {
    if (t && t->kind == TY_SELF) t = t->as.inner;
    if (t && t->kind == TY_EXIST) t = t->as.exist.superclass;
    if (t && (t->kind == TY_PARAM || t->kind == TY_ASSOC)) t = ty_superclass(f->cx, t, in);      /* `C: Base<T>` */
    while (t && t->kind == TY_NOMINAL && t->as.nominal.decl != owner) t = ty_superclass(f->cx, t, in);
    return t && t->kind == TY_NOMINAL ? t : TQ_UNKNOWN(f, "the member belongs to a type that is not above the base");
}

/* ---- Choosing among declarations of one name ---- */

static bool kind_fits(const Dcl *d, TcDeclRefKind kind) {
    switch (kind) {
        case TC_REF_VAR: case TC_REF_PROPERTY: return d->kind == DCL_VAR;
        case TC_REF_FUNC: case TC_REF_METHOD: case TC_REF_OPERATOR: return d->kind == DCL_FUNC;
        case TC_REF_INIT: return d->kind == DCL_INIT;
        case TC_REF_CASE: return d->kind == DCL_CASE;
        case TC_REF_SUBSCRIPT: return d->kind == DCL_SUBSCRIPT;
        case TC_REF_TYPE: return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS;
        default: return false;
    }
}

/* What the checker recorded for the parameter of that name, NULL if nothing. */
static const TcType *binding(const TcCallResolution *call, StrView name) {
    for (uint32_t i = call->substitution_count; i-- > 0;)
        if (sv_eq(call->substitutions[i].name, name)) return call->substitutions[i].type;
    return NULL;
}

/* Argument number `i` as written, trailing closures last. */
const AstExpr *tq_argument(const AstExpr *whole, uint32_t i) {
    if (whole && (whole->kind == EXPR_BINARY || whole->kind == EXPR_ASSIGN))
        return i ? whole->as.op_expr.rhs : whole->as.op_expr.lhs;
    if (!whole || (whole->kind != EXPR_CALL && whole->kind != EXPR_SUBSCRIPT)) return NULL;
    if (i < whole->as.call.arg_count) return whole->as.call.args[i].value;
    i -= whole->as.call.arg_count;
    return i < whole->as.call.trailer_count ? whole->as.call.trailers[i].closure : NULL;
}

/* What a function that one of the two describes can be used as: they differ in nothing but @Sendable. NULL: in more. */
static const Ty *join_functions(TqFile *f, const Ty *a, const Ty *b) {
    if (a == b) return a;
    if (a->kind != TY_FUNC || b->kind != TY_FUNC || a->as.func.sendable == b->as.func.sendable) return NULL;
    TyFunc func = a->as.func.sendable ? a->as.func : b->as.func;
    const Ty *plain = a->as.func.sendable ? b : a;
    func.sendable = false;
    return ty_func(f->cx, &func) == plain ? plain : NULL;
}

/* The number of a generic parameter among all of `sig`. */
static uint32_t sig_number(const GenSig *sig, const Ty *param) {
    uint32_t at = param->as.param.index;
    for (uint32_t d = 0; d < param->as.param.depth && d < sig->depth_count; ++d) at += sig->depth_counts[d];
    return at;
}

/* A tuple argument normally takes its type from the call. To infer that call's
 * substitutions, use the independent types of its elements before conversion. */
static const Ty *argument_shape(TqFile *f, const AstExpr *e) {
    if (e->kind != EXPR_TUPLE || e->as.tuple.elem_count < 2) {
        TqNode *n = tq_node(f, e);
        return n ? tq_expr_type(f, n) : NULL;
    }
    uint32_t count = e->as.tuple.elem_count;
    TyElem *elems = ONE_NEW_N(f->cx->scratch, TyElem, count);
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *el = tq_strip(e->as.tuple.elems[i].value);
        if (el->kind == EXPR_CLOSURE || tq_is_literal(el)) return NULL;
        elems[i].label = e->as.tuple.elems[i].label;
        if (!(elems[i].type = argument_shape(f, el))) return NULL;
    }
    return ty_tuple(f->cx, elems, count);
}

/* A function type of the checker does not say all, but those of the arguments do, also with the function inside of an
 * array or a tuple. A closure or literal has none of its own; a list has what its elements say. */
static const Ty *function_argument(TqFile *f, const Dcl *d, uint32_t at, const TcCallResolution *call,
                                   const AstExpr *whole, const TcType *found) {
    const GenSig *sig = NULL;
    const Ty *declared = dcl_type(f->cx, d);
    const Ty *all = NULL;
    bool closure = false;
    if (!dcl_sig(f->cx, d, &sig) || !sig || !ty_is(declared, TY_FUNC)) return NULL;
    for (uint32_t i = 0; i < call->argument_count; ++i) {
        const AstExpr *e = tq_argument(whole, i) ? tq_strip(tq_argument(whole, i)) : NULL;
        uint32_t p = call->argument_to_parameter[i];
        if (!e || p >= declared->as.func.param_count) continue;
        if (tq_is_literal(e) && (found->kind == TC_TY_FUNC || (e->kind != EXPR_ARRAY && e->kind != EXPR_DICT))) continue;
        if (e->kind == EXPR_CLOSURE) {
            const Ty *want = declared->as.func.params[p].type;
            closure |= want->kind == TY_PARAM && sig_number(sig, want) == at;
            continue;
        }
        const Ty *have = argument_shape(f, e);
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
        const TyParam *to = &declared->as.func.params[p];        /* the right side of ?? is what the closure around it gives */
        const Ty *takes = to->autoclosure && ty_is(to->type, TY_FUNC) ? to->type->as.func.result : to->type;
        if (!have || !tq_match(takes, have, sig, types) || !types[at]) continue;
        if (!tq_agrees(f, types[at], found)) continue;
        if (!(all = all ? join_functions(f, all, types[at]) : types[at])) return NULL;
    }
    if (!all || !closure || all->kind != TY_FUNC || !all->as.func.sendable) return all;
    TyFunc func = all->as.func;                             /* a closure is @Sendable only where that is asked for */
    func.sendable = false;
    return ty_func(f->cx, &func);
}

static const TcType *method_signature(TqFile *f, const Dcl *d, const AstExpr *name, const TcType *tc) {
    /* An unbound instance method named through its type is curried: `(Self) -> (Params) -> Ret`. */
    if (tc && tc->kind == TC_TY_FUNC && d->kind == DCL_FUNC && !(d->flags & DCL_F_STATIC) && tc->as.func.param_count == 1 &&
        name->kind == EXPR_MEMBER) {
        const TcType *bt = tc_expr_type(f->mod->tc, name->as.member.base);
        if (bt && tc_resolve(f->mod->tc, (TcType *)(uintptr_t)bt)->kind == TC_TY_METATYPE) {
            const TcType *inner = tc_resolve(f->mod->tc, tc->as.func.ret);
            if (inner->kind == TC_TY_FUNC) return inner;
        }
    }
    return tc;
}

/* A function that is named and not called: its type arguments show in the type that the checker found for the name. */
static const Ty *value_argument(TqFile *f, const Dcl *d, uint32_t at, const AstExpr *name, const TqPlace *place) {
    const GenSig *sig = NULL;
    const Ty *declared = dcl_type(f->cx, d);
    const TcType *found = tc_expr_type(f->mod->tc, name);
    if (found) found = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)found);
    found = method_signature(f, d, name, found);
    if (dcl_sig(f->cx, d, &sig) && sig && ty_is(declared, TY_FUNC) && found && found->kind == TC_TY_FUNC &&
        found->as.func.param_count == declared->as.func.param_count) {
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
        for (uint32_t p = 0; p <= found->as.func.param_count && !types[at]; ++p) {
            const bool last = p == found->as.func.param_count;
            const Ty *part = last ? declared->as.func.result : declared->as.func.params[p].type;
            const Ty *have = ty_is_dependent(part) ? tq_type_of(f, last ? found->as.func.ret : found->as.func.params[p].type, place) : NULL;
            if (have) (void)tq_match(part, have, sig, types);
        }
        if (types[at]) return types[at];
    }
    return TQ_UNKNOWN(f, "a type argument of a function that is not called is not known");
}

/* The generic parameters that `d` declares itself start at this number. */
static uint32_t own_params_from(TqFile *f, const Dcl *d, const GenSig *sig) {
    const GenSig *outer = NULL;
    const Dcl *context = d->kind == DCL_ACCESSOR && d->parent ? d->parent->parent : d->parent;
    if (!context || context->kind == DCL_MODULE || !dcl_sig(f->cx, context, &outer) || !outer) return 0;
    return outer->param_count < sig->param_count ? outer->param_count : sig->param_count;
}

/* The checker's name for the parameter that `some P` makes, also in an image. */
static bool is_unwritten(StrView name) { return sv_starts_with_cstr(name, "some ") || (name.len && name.ptr[0] == '$'); }

/* The same for number `at` of `sig`, which `some P` makes: these have no names, but on both sides the order of their places. */
static const TcType *unnamed_binding(TqFile *f, const Dcl *d, const GenSig *sig, uint32_t at, const TcCallResolution *call) {
    const uint32_t from = own_params_from(f, d, sig);
    uint32_t before = 0, all = 0, seen = 0;
    const TcType *found = NULL;
    for (uint32_t depth = 0, k = 0; depth < sig->depth_count; ++depth) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; ++i, ++k) {
            if (k < from || dcl_generic_name(f->cx, d, depth, i).len) continue;
            before += k < at;
            all++;
        }
    }
    for (uint32_t i = call->receiver_substitution_count; i < call->substitution_count; ++i) {
        if (!is_unwritten(call->substitutions[i].name)) continue;
        if (seen++ == before) found = call->substitutions[i].type;
    }
    return seen == all ? found : NULL;
}

/* Without a record the type argument shows where a parameter has just this type, or throws it. */
/* The second type argument of `type(of: list)`, where the type of the list has a function in it. */
static const Ty *type_of_argument(TqFile *f, const Dcl *d, const AstExpr *whole, const TcType *found) {
    const StrView *texts = NULL;
    uint32_t count = 0;
    if (found->kind != TC_TY_METATYPE || !dcl_semantics(f->cx, d, &texts, &count)) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        if (!sv_eq_cstr(texts[i], "typechecker.type(of:)")) continue;
        TqNode *n = tq_argument(whole, 0) ? tq_node(f, tq_argument(whole, 0)) : NULL;
        const Ty *t = n ? tq_expr_type(f, n) : NULL;
        return t && tq_agrees(f, t, found->as.inner) ? ty_metatype(f->cx, t) : NULL;
    }
    return NULL;
}

static const Ty *subst_known(OneCx *cx, const GenSig *sig, const Ty *const *known, uint32_t known_count,
                             const GenSig *in, const Ty *t) {
    if (!t || !ty_is_dependent(t)) return t;
    if (t->kind == TY_PARAM) {
        uint32_t num = sig_number(sig, t);
        return num < known_count && known[num] ? known[num] : t;
    }
    if (t->kind == TY_ASSOC) {
        const Ty *base = subst_known(cx, sig, known, known_count, in, t->as.assoc.base);
        if (!base || base == t->as.assoc.base) return t;
        const Ty *res = ty_assoc(cx, base, t->as.assoc.assoc, in);
        return res && ty_known(res) ? ty_reduce(cx, res, in) : t;
    }
    if (t->kind == TY_NOMINAL && t->as.nominal.arg_count) {
        const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, t->as.nominal.arg_count);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            args[i] = subst_known(cx, sig, known, known_count, in, t->as.nominal.args[i]);
        return ty_nominal(cx, ty_decl(t), args, t->as.nominal.arg_count);
    }
    return t;
}

static const Ty *closure_result_type(TqFile *f, const AstExpr *cl, const GenSig *sig, const Ty *const *known,
                                     uint32_t known_count, const GenSig *in, const Ty *fn_ty, const TqPlace *place) {
    if (!ty_is(fn_ty, TY_FUNC)) return NULL;
    if (cl->as.closure.ret_type) {
        bool left_out = false;
        const Ty *ret = tq_resolve_open(f, cl->as.closure.ret_type, place, &left_out);
        return !left_out ? ret : NULL;
    }
    if (cl->as.closure.body_count != 1 || !cl->as.closure.body[0]) return NULL;
    const AstStmt *s = cl->as.closure.body[0];
    if (s->kind != STMT_EXPR && s->kind != STMT_RETURN) return NULL;
    const AstExpr *val = s->as.expr ? tq_strip(s->as.expr) : NULL;
    if (!val) return NULL;
    if (val->kind == EXPR_SELF) return tq_place_self(f, place);
    /* The closure's parameter types can still depend on the outer call. A
     * selected function with a concrete result already tells us whether a
     * protocol name in that result is an existential, even on such a base. */
    if (val->kind == EXPR_CALL) {
        const TcCallResolution *r = tc_resolved_call(f->mod->tc, val);
        const Dcl *callee = r && r->declaration ? decl_with_sub(f, r->declaration, 0) : NULL;
        const Ty *type = callee && callee->kind == DCL_FUNC ? dcl_type(f->cx, callee) : NULL;
        const Ty *result = ty_is(type, TY_FUNC) ? type->as.func.result : NULL;
        return ty_known(result) && !ty_is_dependent(result) && tq_agrees(f, result, r->result_type) ? result : NULL;
    }
    if (val->kind == EXPR_MEMBER) {
        const TcDeclRef *decl = tc_expr_decl(f->mod->tc, val);
        if (!decl || decl->kind != TC_REF_METHOD || decl->is_static) return NULL;
        const AstExpr *base = tq_strip(val->as.member.base);
        TqNode *receiver = base ? tq_node(f, base) : NULL;
        TqVar *arg = receiver ? receiver->var : NULL;
        if (!arg || arg->kind != TQ_VAR_CLOSURE_PARAM || arg->closure != cl || arg->sub >= fn_ty->as.func.param_count)
            return NULL;
        /* The closure result depends on the member, but the receiver only
         * depends on the input. Resolve it before asking for the method,
         * which would otherwise need the complete closure signature. */
        if (arg->state == TQ_UNASKED) {
            const Ty *input = subst_known(f->cx, sig, known, known_count, in, fn_ty->as.func.params[arg->sub].type);
            const TcType *seen = tc_expr_type(f->mod->tc, base);
            if (!input || !ty_known(input) || !seen || tq_type_of(f, seen, place) != input) return NULL;
            arg->type = input;
            arg->state = TQ_DONE;
        }
        TqNode *member = tq_node(f, val);
        return member ? tq_expr_type(f, member) : NULL;
    }
    if (val->kind != EXPR_IDENT) return NULL;
    StrView name = val->as.ident.name;
    uint32_t idx = UINT32_MAX;
    if (name.len == 2 && name.ptr[0] == '$' && name.ptr[1] >= '0' && name.ptr[1] <= '9') {
        idx = (uint32_t)(name.ptr[1] - '0');
    } else {
        for (uint32_t i = 0; i < cl->as.closure.param_count; ++i) {
            StrView pname = cl->as.closure.params[i].second_name.name.len ? cl->as.closure.params[i].second_name.name
                                                                          : cl->as.closure.params[i].first_name.name;
            if (sv_eq(pname, name)) {
                idx = i;
                break;
            }
        }
    }
    if (idx < fn_ty->as.func.param_count) {
        if (idx < cl->as.closure.param_count && cl->as.closure.params[idx].type) {
            bool left_out = false;
            const Ty *pt = tq_resolve_open(f, cl->as.closure.params[idx].type, place, &left_out);
            if (!left_out && pt) return pt;
        }
        const Ty *raw = fn_ty->as.func.params[idx].type;
        const Ty *sub = subst_known(f->cx, sig, known, known_count, in, raw);
        return sub && sub != raw && !ty_is(sub, TY_ASSOC) ? sub : NULL;
    }
    return NULL;
}

static bool match_with_packs(OneCx *cx, const Ty *want, const Ty *have, const GenSig *sig, const Ty **types) {
    if (!want || !have || !sig) return false;
    if (want->kind == TY_PACK_EXPANSION && have->kind == TY_PACK_EXPANSION &&
        want->as.inner->kind == TY_PARAM && want->as.inner->as.param.is_pack) {
        uint32_t at = want->as.inner->as.param.index;
        for (uint32_t d = 0; d < want->as.inner->as.param.depth; ++d) at += sig->depth_counts[d];
        if (at >= sig->param_count) return false;
        const Ty *each = ty_pack_expansion(cx, have->as.inner);
        const Ty *packed = ty_pack(cx, &each, 1);
        if (types[at] && types[at] != packed) return false;
        types[at] = packed;
        return true;
    }
    if (want->kind == TY_FUNC && have->kind == TY_FUNC &&
        want->as.func.param_count == have->as.func.param_count) {
        for (uint32_t i = 0; i < want->as.func.param_count; ++i)
            (void)match_with_packs(cx, want->as.func.params[i].type, have->as.func.params[i].type, sig, types);
        (void)match_with_packs(cx, want->as.func.result, have->as.func.result, sig, types);
        if (want->as.func.thrown && have->as.func.thrown)
            (void)match_with_packs(cx, want->as.func.thrown, have->as.func.thrown, sig, types);
        return true;
    }
    return tq_match(want, have, sig, types);
}

/* When the checker's recorded type argument is ambiguous (e.g. a protocol inside its own extension, where it could be
 * Self or the existential), recover it by matching the argument expressions' resolved types or a closure result. */
static const Ty *matched_argument(TqFile *f, const Dcl *d, uint32_t at, const TcCallResolution *call,
                                  const AstExpr *whole, const TcType *found, const Ty *const *known,
                                  uint32_t known_count, const TqPlace *place) {
    const GenSig *sig = NULL;
    const GenSig *in = tq_place_sig(f, place);
    const Ty *declared = dcl_type(f->cx, d);
    const Ty *all = NULL;
    if (!call || !dcl_sig(f->cx, d, &sig) || !sig || !ty_is(declared, TY_FUNC)) return NULL;
    for (uint32_t i = 0; i < call->argument_count; ++i) {
        const AstExpr *e = tq_argument(whole, i) ? tq_strip(tq_argument(whole, i)) : NULL;
        uint32_t p = call->argument_to_parameter[i];
        if (!e || p >= declared->as.func.param_count) continue;
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
        const TyParam *to = &declared->as.func.params[p];
        if (e->kind == EXPR_CLOSURE) {
            const Ty *fn = ty_wrapped(f->cx, to->type) ? ty_wrapped(f->cx, to->type) : to->type;
            const Ty *ret = closure_result_type(f, e, sig, known, known_count, in, fn, place);
            if (!ret || !ty_is(fn, TY_FUNC)) continue;
            const Ty *want = fn->as.func.result;
            const bool ok = tq_match(want, ret, sig, types) && types[at];
            const Ty *inside = !ok && !ty_wrapped(f->cx, ret) ? ty_wrapped(f->cx, want) : NULL;
            if (!ok && (!inside || !tq_match(inside, ret, sig, types) || !types[at])) continue;
        } else {
            if (tq_is_literal(e) && e->kind != EXPR_ARRAY && e->kind != EXPR_DICT) continue;
            TqNode *n = tq_node(f, e);
            const Ty *have = n ? tq_expr_type(f, n) : NULL;
            const Ty *takes = to->autoclosure && ty_is(to->type, TY_FUNC) ? to->type->as.func.result : to->type;
            if (!have) continue;
            const bool meta_exist = takes->kind == TY_METATYPE && have->kind == TY_EXIST_META;
            const bool ok = (meta_exist ? tq_match(takes->as.inner, have->as.inner, sig, types)
                                        : tq_match(takes, have, sig, types)) && types[at];
            const Ty *inside = !ok && !meta_exist && !ty_wrapped(f->cx, have) ? ty_wrapped(f->cx, takes) : NULL;
            if (!ok && (!inside || !tq_match(inside, have, sig, types) || !types[at])) continue;
        }
        if (!tq_agrees(f, types[at], found)) continue;
        if (all && all != types[at]) return NULL;
        all = types[at];
    }
    if (all) return all;
    TqNode *wn = whole ? tq_node(f, whole) : NULL;
    if (wn && (wn->role == TQ_ROLE_RESULT || wn->role == TQ_ROLE_CAST || (wn->role == TQ_ROLE_BINDING && wn->annotation))) {
        const Ty *want = tq_expr_want(f, wn);
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
        const Ty *res = declared->as.func.result;
        if (want && match_with_packs(f->cx, res, want, sig, types) && types[at] && tq_agrees(f, types[at], found))
            return types[at];
    }
    return NULL;
}

static const Ty *own_argument(TqFile *f, const Dcl *d, uint32_t depth, uint32_t index, uint32_t at,
                              const TcCallResolution *call, const AstExpr *whole, const TqPlace *place,
                              const Ty *const *known, uint32_t known_count) {
    StrView name = dcl_generic_name(f->cx, d, depth, index);
    const GenSig *sig = NULL;
    const TcType *found = !call || !dcl_sig(f->cx, d, &sig) || !sig ? NULL
                        : name.len ? binding(call, name) : unnamed_binding(f, d, sig, at, call);
    if (found) {
        const TcType *plain = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)found);
        const Ty *t = plain->kind == TC_TY_FUNC ? function_argument(f, d, at, call, whole, plain) : NULL;
        if (!t && plain->kind == TC_TY_FUNC && !plain->as.func.is_written)
            t = matched_argument(f, d, at, call, whole, plain, known, known_count, place);
        if (!t) t = tq_type_of(f, found, place);
        if (t || plain->kind == TC_TY_FUNC) return t;
        const char *why = f->why;
        if (tq_has_function(f, plain)) {
            t = function_argument(f, d, at, call, whole, plain);
            if (!t) t = type_of_argument(f, d, whole, plain);
        } else {
            t = matched_argument(f, d, at, call, whole, plain, known, known_count, place);
            if (!t) t = type_of_argument(f, d, whole, plain);
        }
        if (!t) f->why = why;
        return t;
    }
    const Ty *param = ty_param(f->cx, depth, index, false);
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!call && whole) return value_argument(f, d, at, whole, place);
    if (!call || !dcl_params(f->cx, d, &params, &count) || count != call->parameter_count)
        return TQ_UNKNOWN(f, "a type argument is not recorded");
    /* An operator chosen via a protocol records the requirement's substituted
     * operands. Its witness may introduce its own parameters inside them. */
    if (call->operator_self && sig && at < sig->param_count) {
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count);
        for (uint32_t i = 0; i < known_count; ++i) types[i] = known[i];
        bool matched = true;
        for (uint32_t i = 0; matched && i < count; ++i) {
            if (!ty_is_dependent(params[i].type)) continue;
            const Ty *have = tq_type_of(f, call->parameter_types[i], place);
            matched = have && tq_match(params[i].type, have, sig, types);
        }
        if (matched && types[at]) return types[at];
    }
    for (uint32_t p = 0; p < count; ++p) {
        if (params[p].type == param) return tq_type_of(f, call->parameter_types[p], place);
        if (params[p].type->kind != TY_FUNC || params[p].type->as.func.thrown != param) continue;
        for (uint32_t i = 0; i < call->argument_count; ++i) {
            const AstExpr *e = call->argument_to_parameter[i] == p ? tq_argument(whole, i) : NULL;
            if (e) return tq_error_argument(f, e);
        }
    }
    return TQ_UNKNOWN(f, "a type argument is not recorded");
}

/* The type arguments of its own parameters that the checker recorded by name. */
static uint32_t recorded(TqFile *f, const Dcl *d, const GenSig *sig, uint32_t from, const TcCallResolution *call) {
    uint32_t n = 0;
    for (uint32_t depth = 0, at = 0; depth < sig->depth_count; ++depth) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; ++i, ++at) {
            StrView name = at < from ? sv_empty() : dcl_generic_name(f->cx, d, depth, i);
            n += name.len && binding(call, name);
        }
    }
    return n;
}

typedef struct Fit {
    const Dcl *decl;
    uint32_t recorded, own;         /* generic parameters that it declares itself */
    bool labels;                    /* it has the labels of the use */
    bool unsure;                    /* not known well enough to say that it does not fit */
} Fit;

static bool fits_call(TqFile *f, const Dcl *d, const TqUse *use, bool by_result, Fit *fit) {
    const TcCallResolution *call = use->call;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(f->cx, d, &params, &count)) {
        fit->unsure = true;
        return tq_unknown_dcl(f, d, "the parameters of a declaration are not known") != NULL;
    }
    if (count != call->parameter_count) return TQ_NO(f, "no declaration has the parameters of the use");
    bool *given = ONE_NEW_N(f->cx->scratch, bool, count + 1);
    for (uint32_t i = 0; i < call->argument_count; ++i) {
        uint32_t p = call->argument_to_parameter[i];
        if (p >= count) return TQ_NO(f, "no declaration has the parameters of the use");
        if (i < use->arg_count && !given[p]) {
            StrView label = use->args[i].label;
            if (sv_eq_cstr(label, "_")) label = sv_empty();
            if (!sv_eq(label, params[p].label)) return TQ_NO(f, "no declaration has the labels of the use");
        }
        given[p] = true;
    }
    fit->labels = true;
    for (uint32_t p = 0; p < count; ++p) {
        if (!given[p] && params[p].def == DCL_DEF_NONE && !params[p].variadic)
            return TQ_NO(f, "no declaration has the defaults of the use");
        if (!params[p].variadic && !tq_agrees(f, params[p].type, call->parameter_types[p]))
            return TQ_NO(f, "no declaration has the parameter types of the use");
    }
    const Ty *whole = dcl_type(f->cx, d), *result = ty_is(whole, TY_FUNC) ? whole->as.func.result : NULL;
    if (result && by_result && d->kind != DCL_INIT && !tq_agrees(f, result, call->result_type))
        return TQ_NO(f, "no declaration has the result of the use");
    const GenSig *sig = NULL;
    if (!dcl_sig(f->cx, d, &sig)) {
        fit->unsure = true;
        return tq_unknown_dcl(f, d, "the signature of a declaration is not known") != NULL;
    }
    uint32_t from = sig ? own_params_from(f, d, sig) : 0;
    fit->recorded = sig ? recorded(f, d, sig, from, call) : 0;
    fit->own = sig ? sig->param_count - from : 0;
    const Dcl *nominal = dcl_nominal(f->cx, d);
    const Substs *subs = NULL;
    if (!sig || (nominal && !use->base) || dcl_is_in_code(d)) return true;
    f->undecided = false;
    if (tq_substs(f, d, use->base, call, use->whole, use->place, &subs)) return true;
    fit->unsure = f->undecided;
    return false;
}

static bool in_protocol_extension(OneCx *cx, const Dcl *d) {
    const Dcl *nominal = d->parent && d->parent->kind == DCL_EXTENSION ? dcl_nominal(cx, d) : NULL;
    return nominal && nominal->kind == DCL_PROTOCOL;
}

/* A requirement stands for its default, but on a `concrete` type only the default is called. The plain one
 * goes before the generic one, but not if the checker recorded type arguments: then there is no answer. */
static bool goes_before(TqFile *f, const Fit *a, const Fit *b, bool concrete) {
    bool here = a->decl->parent && a->decl->parent->kind == DCL_PROTOCOL;
    bool there = b->decl->parent && b->decl->parent->kind == DCL_PROTOCOL;
    if (here && !there && in_protocol_extension(f->cx, b->decl)) return !concrete;
    if (there && !here && in_protocol_extension(f->cx, a->decl)) return concrete;
    if (a->recorded != b->recorded) {
        bool more = a->recorded > b->recorded;
        return more && (a->own == b->own || a->own < b->own);
    }
    return a->own != b->own ? a->own < b->own : tq_more_special(f, a->decl, b->decl);
}

static bool fits_value(TqFile *f, const Dcl *d, const TqUse *use, bool by_result, Fit *fit) {
    if (!use->whole || (d->kind != DCL_INIT && d->kind != DCL_FUNC && d->kind != DCL_CASE)) return true;
    const TcType *tc = tc_expr_type(f->mod->tc, use->whole);
    if (tc) tc = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc);
    while (tc && tc->kind == TC_TY_OPTIONAL) {
        if (d->kind == DCL_CASE && d->parent == dcl_known(f->cx, DCL_K_OPTIONAL) && sv_eq_cstr(d->name, "none")) break;
        const TcType *inner = tc_resolve(f->mod->tc, tc->as.inner);
        if (inner->kind != TC_TY_FUNC) break;
        tc = inner;
    }
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!tc || tc->kind != TC_TY_FUNC) {
        if (d->kind != DCL_CASE) return true;
        if (!dcl_params(f->cx, d, &params, &count)) {
            fit->unsure = true;
            return tq_unknown_dcl(f, d, "the parameters of a declaration are not known") != NULL;
        }
        return count == 0 || TQ_NO(f, "no declaration has the parameters of the use");
    }
    tc = method_signature(f, d, use->whole, tc);
    if (!dcl_params(f->cx, d, &params, &count)) {
        fit->unsure = true;
        return tq_unknown_dcl(f, d, "the parameters of a declaration are not known") != NULL;
    }
    if (count != tc->as.func.param_count) return TQ_NO(f, "no declaration has the parameters of the use");
    if (use->args && use->arg_count) {
        if (use->arg_count != count) return TQ_NO(f, "no declaration has the labels of the use");
        for (uint32_t p = 0; p < count; ++p) {
            StrView label = use->args[p].label;
            if (sv_eq_cstr(label, "_")) label = sv_empty();
            if (!sv_eq(label, params[p].label)) return TQ_NO(f, "no declaration has the labels of the use");
        }
        fit->labels = true;
    }
    const GenSig *sig = NULL;
    if (!dcl_sig(f->cx, d, &sig)) {
        fit->unsure = true;
        return tq_unknown_dcl(f, d, "the signature of a declaration is not known") != NULL;
    }
    uint32_t from = sig ? own_params_from(f, d, sig) : 0;
    fit->own = sig ? sig->param_count - from : 0;
    const Dcl *nominal = dcl_nominal(f->cx, d);
    const Substs *subs = NULL;
    if (sig && !(nominal && !use->base) && !dcl_is_in_code(d)) {
        f->undecided = false;
        if (!tq_substs(f, d, use->base, NULL, use->whole, use->place, &subs)) {
            fit->unsure = f->undecided;
            return false;
        }
    }
    const Ty *whole = dcl_type(f->cx, d);
    if (ty_known(whole) && subs) whole = ty_subst(f->cx, whole, subs, tq_place_sig(f, use->place));
    if (!ty_known(whole) || whole->kind != TY_FUNC || whole->as.func.param_count != count)
        return TQ_NO(f, "no declaration has the parameter types of the use");
    for (uint32_t p = 0; p < count; ++p) {
        if (params[p].variadic != tc->as.func.params[p].is_variadic ||
            (whole->as.func.params[p].own == TY_OWN_INOUT) != tc->as.func.params[p].is_inout)
            return TQ_NO(f, "no declaration has the parameter types of the use");
        if (!params[p].variadic && !tq_agrees(f, whole->as.func.params[p].type, tc->as.func.params[p].type))
            return TQ_NO(f, "no declaration has the parameter types of the use");
    }
    const bool d_throws = (d->flags & DCL_F_THROWS) != 0 || whole->as.func.thrown != NULL;
    const bool d_async = (d->flags & DCL_F_ASYNC) != 0 || whole->as.func.async;
    if (d_throws != tc->as.func.is_throws || d_async != tc->as.func.is_async)
        return TQ_NO(f, "no declaration has the effects of the use");
    const TcType *tc_ret = tc_resolve(f->mod->tc, tc->as.func.ret);
    if (d->kind == DCL_INIT) {
        if ((ty_wrapped(f->cx, whole->as.func.result) != NULL) != (tc_ret->kind == TC_TY_OPTIONAL))
            return TQ_NO(f, "no declaration has the result of the use");
    } else if (by_result && !tq_agrees(f, whole->as.func.result, tc_ret)) {
        return TQ_NO(f, "no declaration has the result of the use");
    }
    return true;
}

static const Dcl *choose(TqFile *f, const DclList *all, const TqUse *use, bool by_result) {
    ONE_VEC(Fit) fits = {0};
    const char *why = NULL;
    bool labels = false;            /* `why` is about one with the labels of the use */
    for (uint32_t i = 0; i < all->count; ++i) {
        const Dcl *d = all->items[i];
        if (!kind_fits(d, use->kind) || (d->flags & DCL_F_UNAVAILABLE)) continue;
        bool either = use->is_static < 0 || d->kind == DCL_INIT || d->kind == DCL_CASE;
        if (!either && ((d->flags & DCL_F_STATIC) != 0) != (use->is_static != 0)) continue;
        Fit fit = {.decl = d};
        if (use->call ? fits_call(f, d, use, by_result, &fit) : fits_value(f, d, use, by_result, &fit)) {
            *ONE_PUSH(f->cx->scratch, &fits) = fit;
            continue;
        }
        if (fit.unsure) return NULL;
        if (!why || fit.labels || !labels) why = f->why;
        labels |= fit.labels;
    }
    if (!fits.count) return TQ_UNKNOWN(f, why ? why : "no declaration fits the use");
    const Fit *best = &fits.items[0];
    bool concrete = use->base && use->base->kind == TY_NOMINAL;
    for (uint32_t i = 1; i < fits.count; ++i)
        if (goes_before(f, &fits.items[i], best, concrete)) best = &fits.items[i];
    for (uint32_t i = 0; i < fits.count; ++i)
        if (&fits.items[i] != best && !goes_before(f, best, &fits.items[i], concrete))
            return TQ_UNKNOWN(f, "several declarations fit the use");
    return best->decl;
}

const Dcl *tq_choose(TqFile *f, const DclList *all, const TqUse *use) {
    const Dcl *d = choose(f, all, use, true);
    if (!d || !use->call || d->kind == DCL_INIT) return d;
    /* Another one would be better but for its result. Then what the place wants decides, and that is not known here. */
    const Dcl *freely = choose(f, all, use, false);
    return !freely || freely == d ? d : TQ_UNKNOWN(f, "an overload that the result decides");
}

static const char *library_module(const TqFile *f, const TcDeclRef *ref) {
    const SdkSwiftV2 *sdk = f->mod->sdk;
    /* Without a table the checker knows functions of the standard library, and no others. */
    if (!sdk && ref->origin == TC_ORIGIN_BUILTIN && ref->kind == TC_REF_FUNC) return "Swift";
    if (!sdk || ref->origin != TC_ORIGIN_SDK || !ref->library || ref->kind != TC_REF_FUNC) return NULL;
    const SdkV2Func *func = ref->library;
    return func->mod_idx < sdk->hdr->nmodules ? sdk->strtab + sdk->modules[func->mod_idx].name_off : NULL;
}

static const Dcl *same_constant(OneCx *cx, const DclList *all) {
    if (!all->count) return NULL;
    const Dcl *first = all->items[0];
    const struct SdkForeign *f0 = first->kind == DCL_VAR ? dcl_foreign(cx, first) : NULL;
    const Ty *t0 = first->kind == DCL_VAR ? dcl_type(cx, first) : NULL;
    if (!f0 || f0->kind != SDK_FOREIGN_CONSTANT || !f0->value_kind || !ty_known(t0)) return NULL;
    for (uint32_t i = 1; i < all->count; ++i) {
        const Dcl *d = all->items[i];
        const struct SdkForeign *fi = d->kind == DCL_VAR ? dcl_foreign(cx, d) : NULL;
        const Ty *ti = d->kind == DCL_VAR ? dcl_type(cx, d) : NULL;
        if (!fi || fi->kind != SDK_FOREIGN_CONSTANT || fi->value_kind != f0->value_kind || ti != t0) return NULL;
        if (f0->value_kind == 1 && fi->int_value != f0->int_value) return NULL;
        if (f0->value_kind == 2 && memcmp(&fi->float_value, &f0->float_value, sizeof f0->float_value)) return NULL;
        if (f0->value_kind == 3 && (!fi->str_value || !f0->str_value || strcmp(fi->str_value, f0->str_value)))
            return NULL;
    }
    return first;
}

const Dcl *tq_library_decl(TqFile *f, const TcDeclRef *ref, const TqUse *use) {
    DclList all = {0};
    if (ref->owner_name.len) {
        const Dcl *owner = type_decl(f, use->place, ref->owner_module, ref->owner_name, ref->owner_type - 1u);
        if (!owner) return NULL;
        if (!dcl_lookup(f->cx, owner, use->name, &all))
            return TQ_UNKNOWN(f, "the members of a library type are not known");
        const Dcl *d = all.count ? tq_choose(f, &all, use) : NULL;
        if (d || !use->base) return d ? d : TQ_UNKNOWN(f, f->why);
    }
    /* The checker lists what protocols give under the name of the type; the type's own members come first. */
    const GenSig *in = tq_place_sig(f, use->place);
    for (int protocols = 0; use->base && protocols < 2; ++protocols) {
        TqDcls found = {0};
        if (!tq_reachable(f, use->base, in, use->name, protocols, &found)) return NULL;
        all = (DclList){found.items, found.count};
        const Dcl *d = found.count ? tq_choose(f, &all, use) : NULL;
        if (d) return d;
        if (protocols) return found.count ? NULL : TQ_UNKNOWN(f, "no declaration of that name");
    }
    const char *module = library_module(f, ref);
    const Dcl *from = module ? dcl_module(f->cx, sv_from_cstr(module)) : NULL;
    if (!from && ref->kind == TC_REF_VAR && !ref->owner_name.len &&
        dcl_top_named(f->cx, f->cx->file, use->name, &all) && all.count) {
        if (all.count == 1) return all.items[0];
        const Dcl *same = same_constant(f->cx, &all);
        if (same) return same;
        return tq_choose(f, &all, use);
    }
    if (!from || !dcl_lookup(f->cx, from, use->name, &all)) return TQ_UNKNOWN(f, "a global function of a library");
    return tq_choose(f, &all, use);
}

/* ---- Substitutions ---- */

/* Gives the reason why `types` do not have what `sig` wants. Whether it cannot be told if one of them conforms. */
static bool conformance_open(TqFile *f, const GenSig *sig, const Ty *const *types, const GenSig *in) {
    f->why = "a type argument does not conform";
    for (uint32_t i = 0; i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        const Conf *conf = NULL;
        if (r->kind != GEN_CONFORMS || r->subject->kind != TY_PARAM) continue;
        uint32_t at = r->subject->as.param.index;
        for (uint32_t d = 0; d < r->subject->as.param.depth; ++d) at += sig->depth_counts[d];
        TyAnswer answer = ty_conforms(f->cx, types[at], r->proto, in, &conf);
        if (answer == TY_YES) continue;
        const char *text = answer == TY_NO ? "%s does not conform to %.*s" : "whether %s conforms to %.*s is not known";
        f->why = one_printf(f->cx->arena, text, ty_str(f->cx, types[at]), (int)r->proto->name.len, r->proto->name.ptr);
        if (answer == TY_CANNOT_TELL) return true;
    }
    return false;
}

/* A compound assignment may identify the operator without a call record. Use the independently
 * typed operands to complete its substitutions, preserving the arguments of the enclosing type. */
static bool assignment_arguments(TqFile *f, const Dcl *d, const AstExpr *whole, const GenSig *sig, const Ty **types) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(f->cx, d, &params, &count) || count != 2) return false;
    for (uint32_t p = 0; p < count; p++) {
        if (!ty_is_dependent(params[p].type)) continue;
        const AstExpr *e = tq_strip(tq_argument(whole, p));
        if (!e || tq_is_literal(e) || e->kind == EXPR_CLOSURE) continue;
        TqNode *n = tq_node(f, e);
        const Ty *have = n ? tq_expr_type(f, n) : NULL;
        if (!have || !tq_match(params[p].type, have, sig, types)) return false;
    }
    for (uint32_t i = 0; i < sig->param_count; i++) if (!types[i]) return false;
    return true;
}

bool tq_substs(TqFile *f, const Dcl *d, const Ty *base, const TcCallResolution *call, const AstExpr *whole,
               const TqPlace *place, const Substs **out) {
    *out = NULL;
    const GenSig *sig = NULL;
    if (!dcl_sig(f->cx, d, &sig))
        return tq_unknown_dcl(f, d, "the signature of a declaration is not known") != NULL;
    if (!sig) return true;
    const GenSig *in = tq_place_sig(f, place);
    const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
    const Dcl *nominal = dcl_nominal(f->cx, d);
    uint32_t n = 0;
    if (nominal && nominal->kind == DCL_PROTOCOL) {
        if (!base) return TQ_NO(f, "a protocol member without a base");
        const Ty *raw = ty_is(base, TY_OPENED) ? base->as.opened.exist : base;
        if (ty_is(raw, TY_EXIST) && raw->as.exist.any_object && !raw->as.exist.proto_count &&
            !raw->as.exist.superclass && sig->param_count == 1 && dcl_may_lack(f->cx, d, base, in))
            return true;
        types[n++] = base->kind == TY_EXIST ? ty_opened(f->cx, 0, base) : base;
    } else if (nominal) {
        const Ty *owner = tq_upcast(f, base, nominal, in);
        if (!owner) return false;
        for (; n < owner->as.nominal.arg_count && n < sig->param_count; ++n) types[n] = owner->as.nominal.args[n];
    } else if (dcl_is_in_code(d)) {
        const GenSig *outer = NULL;
        if (d->parent && !dcl_sig(f->cx, d->parent, &outer)) return false;
        for (uint32_t depth = 0; outer && depth < outer->depth_count; ++depth) {
            for (uint32_t i = 0; i < outer->depth_counts[depth]; ++i, ++n) {
                types[n] = ty_param(f->cx, depth, i, outer->params[n].is_pack);
                if (!outer->params[n].is_pack) continue;
                const Ty *each = ty_pack_expansion(f->cx, types[n]);
                types[n] = ty_pack(f->cx, &each, 1);
            }
        }
    }
    if (!call && whole && whole->kind == EXPR_ASSIGN && n < sig->param_count &&
        !assignment_arguments(f, d, whole, sig, types)) return TQ_NO(f, "the type arguments of a compound assignment");
    for (uint32_t depth = 0, at = 0; depth < sig->depth_count; ++depth) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; ++i, ++at) {
            if (at < n) continue;
            if (!types[at] && !(types[at] = own_argument(f, d, depth, i, at, call, whole, place, types, at))) return false;
            if (!is_value_argument(sig, at, types[at])) return TQ_NO(f, "a value argument");
            if (sig->params[at].is_pack != (types[at]->kind == TY_PACK)) return TQ_NO(f, "a pack argument");
        }
    }
    const TqOpening opening = {.call = call, .whole = whole, .place = place, .in = in};
    if (call && !tq_open_boxes(f, d, sig, own_params_from(f, d, sig), &opening, types)) return false;
    *out = ty_substs(f->cx, sig, types, in);
    if (!*out) {
        f->undecided = conformance_open(f, sig, types, in);
        return false;
    }
    return tq_holds(f->cx, sig, *out, in, false) || TQ_NO(f, "a type argument does not meet a requirement");
}
