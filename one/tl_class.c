/*
 * tl_class.c: what kind of value a type is: trivial, one reference, or known only behind an address. Follows from the
 * declarations alone.
 */
#include "tl_priv.h"
#include "sdk_image.h"

#include <string.h>

/* ---- Remembered answers ---- */

typedef struct TlEntryOf { TlKey key; const void *value; } TlEntryOf;
struct TlTable {
    TlEntryOf *slots;                  /* open addressing; key.what 0: free */
    uint32_t count, cap;
    void *layouts;
};

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

static uint64_t hash_key(const TlKey *k) {
    uint64_t h = mix(k->what, (uint64_t)(uintptr_t)k->a);
    return mix(mix(mix(h, (uint64_t)(uintptr_t)k->b), (uint64_t)(uintptr_t)k->c), (uint64_t)(uintptr_t)k->d);
}

static bool same_key(const TlKey *x, const TlKey *y) {
    return x->what == y->what && x->a == y->a && x->b == y->b && x->c == y->c && x->d == y->d;
}

static TlEntryOf *find_slot(TlEntryOf *slots, uint32_t cap, const TlKey *key) {
    uint32_t at = (uint32_t)hash_key(key) & (cap - 1u);
    while (slots[at].key.what && !same_key(&slots[at].key, key)) at = (at + 1u) & (cap - 1u);
    return &slots[at];
}

static void grow(Arena *arena, struct TlTable *t) {
    uint32_t cap = t->cap ? t->cap * 2u : 256u;
    TlEntryOf *slots = ONE_NEW_N(arena, TlEntryOf, cap);
    for (uint32_t i = 0; i < t->cap; i++) {
        if (t->slots[i].key.what) *find_slot(slots, cap, &t->slots[i].key) = t->slots[i];
    }
    t->slots = slots;
    t->cap = cap;
}

static struct TlTable *table(OneModule *m) {
    if (!m->lowered) m->lowered = ONE_NEW(m->arena, struct TlTable);
    return m->lowered;
}

void **tl_layout_state(OneCx *cx) { return &table(cx->module)->layouts; }

const void **tl_remember(OneCx *cx, TlKey key, bool *known) {
    struct TlTable *t = table(cx->module);
    if (t->count >= t->cap / 2u) grow(cx->module->arena, t);
    TlEntryOf *e = find_slot(t->slots, t->cap, &key);
    *known = e->key.what != 0;
    if (!*known) {
        e->key = key;
        t->count++;
    }
    return &e->value;
}

/* ---- The kinds of values ---- */

static const TlClass not_known;
static const TlClass trivial = {.known = true, .trivial = true, .copyable = true};
static const TlClass counted = {.known = true, .copyable = true};               /* an object that has to be copied */
static const TlClass reference = {.known = true, .single_ref = true, .copyable = true};
static const TlClass in_memory = {.known = true, .address_only = true, .copyable = true};
static const TlClass bits_in_memory = {.known = true, .address_only = true, .trivial = true, .copyable = true};

typedef struct Look {
    OneCx *cx;
    const GenSig *sig;
    bool outside;                      /* see tl_class_outside */
    const struct Look *around;         /* what is being looked at in there: `in`, NULL at the top */
    const Ty *in;
    uint32_t height;                   /* of `in` */
} Look;

static TlClass class_of(const Look *l, const Ty *t);

static void add_part(TlClass *all, TlClass part) {
    all->known &= part.known;
    all->address_only |= part.address_only;
    all->trivial &= part.trivial;
    all->copyable &= part.copyable;
}

/* ---- Builtin types ---- */

static bool starts_with(StrView s, const char *prefix) { return sv_starts_with_cstr(s, prefix); }

static TlClass class_of_builtin(StrView name) {
    static const char *const objects[] = {"NativeObject", "AnyObject", "UnknownObject"};
    static const char *const others[] = {"BridgeObject", "ImplicitActor"};
    static const char *const memory[] = {"DefaultActorStorage", "NonDefaultDistributedActorStorage", "UnsafeValueBuffer",
                                         "FixedArray"};
    static const char *const words[] = {"RawPointer", "Word", "IntLiteral", "RawUnsafeContinuation", "Executor", "Job",
                                        "SILToken", "PackIndex"};
    for (size_t i = 0; i < sizeof objects / sizeof *objects; i++) if (sv_eq_cstr(name, objects[i])) return reference;
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) if (sv_eq_cstr(name, others[i])) return counted;
    for (size_t i = 0; i < sizeof memory / sizeof *memory; i++) if (sv_eq_cstr(name, memory[i])) return in_memory;
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) if (sv_eq_cstr(name, words[i])) return trivial;
    bool number = starts_with(name, "Int") || starts_with(name, "FPIEEE") || starts_with(name, "Vec");
    return number ? trivial : not_known;
}

/* ---- References that do not keep their object ---- */

/* Whether the object behind `t` is counted by the Swift runtime for sure. Only then is `unowned` a plain word; for objects
 * that Objective-C may count, the reference is registered with its address and cannot be moved. */
static TyAnswer is_native(const Look *l, const Ty *t) {
    OneCx *cx = l->cx;
    const Ty *wrapped = ty_wrapped(cx, t);
    if (wrapped) t = wrapped;
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    if (ty_is(t, TY_EXIST)) {
        if (!t->as.exist.superclass) return TY_NO;
        t = t->as.exist.superclass;
    }
    if (!ty_is(t, TY_NOMINAL)) {
        t = ty_superclass(cx, t, l->sig);
        if (!t) return TY_NO;
    }
    for (;; ) {
        const Dcl *d = ty_decl(t);
        if (!d) return TY_CANNOT_TELL;
        if (d->kind == DCL_ACTOR) return TY_YES;
        if (d->kind != DCL_CLASS) return TY_CANNOT_TELL;
        if (dcl_foreign(cx, d) || dcl_reach(cx, d) == DCL_OBJC) return TY_NO;
        const Ty *up = ty_superclass(cx, t, l->sig);
        if (!up) return TY_YES;
        t = up;
    }
}

static TlClass class_of_ref(const Look *l, TyRefKind kind, const Ty *t) {
    if (!ty_known(t)) return not_known;
    if (kind == TY_REF_WEAK) return in_memory;
    if (kind == TY_REF_UNMANAGED) return trivial;
    TyAnswer native = is_native(l, t);
    return native == TY_YES ? counted : native == TY_NO ? in_memory : not_known;
}

/* ---- Structs and enums ---- */

/* The fields may be others where the code of another module runs. */
static bool may_change(const Look *l, const Dcl *d) {
    if (dcl_module_of(d) != dcl_this_module(l->cx)) return (d->flags & DCL_F_RESILIENT) != 0;
    return l->outside && l->cx->options->evolution && !dcl_promises_layout(d);
}

static TlClass class_of_field(const Look *l, const Ty *t, const Dcl *field) {
    DclStorage storage;
    const Ty *type = ty_of_member(l->cx, t, field, l->sig);
    if (!ty_known(type) || !dcl_storage(l->cx, field, &storage)) return not_known;
    return storage.is_ref ? class_of_ref(l, storage.ref, type) : class_of(l, type);
}

/* A C struct with bit fields has bytes that nobody may take for one of its fields, but all that a bit field holds is a
 * number. A C union is imported only when its storage is trivial bytes. */
static TlClass class_of_c_struct(const Look *l, const Ty *t, const Dcl *d) {
    const SdkForeign *c = dcl_foreign(l->cx, d);
    DclList members;
    if (!c) return not_known;
    if (c->kind == SDK_FOREIGN_UNION) return c->size && c->align ? trivial : not_known;
    if (c->kind != SDK_FOREIGN_STRUCT || !dcl_members(l->cx, d, &members)) return not_known;
    TlClass all = trivial;
    for (uint32_t i = 0; i < members.count && all.known; i++) {
        const Dcl *m = members.items[i];
        const SdkForeign *f = m->kind == DCL_VAR && !(m->flags & DCL_F_STATIC) ? dcl_foreign(l->cx, m) : NULL;
        DclStorage storage;
        if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
        if (!dcl_storage(l->cx, m, &storage)) return not_known;
        if (f && f->kind == SDK_FOREIGN_FIELD && (f->flags & SDK_FOREIGN_BITFIELD)) continue;
        if (storage.maybe_stored) {
            /* A field promoted from an anonymous union inside a C struct shares bytes with its siblings; accept it when
             * its own type is known to be trivial. */
            if (!f || f->kind != SDK_FOREIGN_FIELD || !c->size || !c->align) return not_known;
            const TlClass part = class_of_field(l, t, m);
            if (!part.known || !part.trivial) return not_known;
            continue;
        }
        if (storage.stored) add_part(&all, class_of_field(l, t, m));
    }
    return all;
}

static TlClass class_of_struct(const Look *l, const Ty *t, const Dcl *d) {
    DclList fields;
    if (!dcl_fields(l->cx, d, &fields)) return class_of_c_struct(l, t, d);
    TlClass all = trivial;
    for (uint32_t i = 0; i < fields.count && all.known; i++) add_part(&all, class_of_field(l, t, fields.items[i]));
    return all;
}

static TlClass class_of_enum(const Look *l, const Ty *t, const Dcl *d) {
    DclList cases;
    if (!dcl_cases(l->cx, d, &cases)) return not_known;
    const Substs *subs = NULL;
    bool subs_tried = false;
    TlClass all = trivial;
    for (uint32_t i = 0; i < cases.count && all.known; i++) {
        const Dcl *c = cases.items[i];
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(l->cx, c, &params, &count)) return not_known;
        if (!count) continue;
        bool boxed = ((c->flags | d->flags) & DCL_F_INDIRECT) != 0;
        if (boxed) {
            add_part(&all, counted);
            continue;
        }
        if (t->as.nominal.arg_count && !subs_tried) {
            subs = ty_nominal_substs(l->cx, t, l->sig);
            subs_tried = true;
        }
        for (uint32_t k = 0; k < count; k++) {
            const Ty *pt = params[k].type;
            if (t->as.nominal.arg_count && (pt->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_PACK_ELEMENT))) {
                if (!subs) return not_known;
                pt = ty_subst(l->cx, pt, subs, l->sig);
            }
            add_part(&all, class_of(l, pt));
        }
    }
    return all;
}

/* A type that cannot be copied may still be copyable for some arguments: `extension Box: Copyable where T: Copyable`. */
static bool settle_copying(const Look *l, const Ty *t, TlClass *k) {
    const Dcl *copyable = dcl_known(l->cx, DCL_K_COPYABLE);
    if (!copyable) return false;
    const Conf *found;
    TyAnswer answer = ty_conforms(l->cx, t, copyable, l->sig, &found);
    if (answer == TY_CANNOT_TELL) return false;
    k->copyable = answer == TY_YES;
    if (!k->copyable) k->trivial = false;      /* there may be a deinit, and the value is consumed in any case */
    return true;
}

/* ---- Types without an end ----
 * `struct A<T> { var x: A<A<T>>? }` is an error in the source, but nothing here may run forever. In an endless chain some
 * type comes back with arguments that begin as before and are nested deeper, since there are only so many flat types. */

static uint32_t height(OneCx *cx, const Ty *t);

static uint32_t highest(OneCx *cx, const Ty *const *types, uint32_t count) {
    uint32_t most = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t h = height(cx, types[i]);
        if (h > most) most = h;
    }
    return most;
}

static uint32_t highest_part(OneCx *cx, const Ty *t) {
    uint32_t most = 0, h = 0;
    switch (t->kind) {
    case TY_NOMINAL: return highest(cx, t->as.nominal.args, t->as.nominal.arg_count);
    case TY_PACK: return highest(cx, t->as.pack.elems, t->as.pack.count);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++, most = h > most ? h : most) h = height(cx, t->as.tuple.elems[i].type);
        return most;
    case TY_FUNC:
        most = height(cx, t->as.func.result);
        for (uint32_t i = 0; i < t->as.func.param_count; i++, most = h > most ? h : most) h = height(cx, t->as.func.params[i].type);
        return most;
    case TY_ASSOC: return height(cx, t->as.assoc.base);
    case TY_METATYPE:
    case TY_EXIST_META:
    case TY_PACK_EXPANSION: return height(cx, t->as.inner);
    default: return 0;
    }
}

/* How deep the parts of a type are nested. */
static uint32_t height(OneCx *cx, const Ty *t) {
    if (!tl_may_keep(t)) return 1u + highest_part(cx, t);
    const TlKey key = {.what = TL_KEY_HEIGHT, .a = t};
    bool known;
    const uint32_t *found = *tl_remember(cx, key, &known);
    if (found) return *found;
    uint32_t *kept = ONE_NEW(cx->module->arena, uint32_t);
    *kept = 1u + highest_part(cx, t);
    *tl_remember(cx, key, &known) = kept;
    return *kept;
}

static bool begins_alike(const Ty *a, const Ty *b) {
    if (a->as.nominal.decl != b->as.nominal.decl || a->as.nominal.arg_count != b->as.nominal.arg_count) return false;
    for (uint32_t i = 0; i < a->as.nominal.arg_count; i++) {
        const Ty *x = a->as.nominal.args[i], *y = b->as.nominal.args[i];
        if (x->kind != y->kind || ty_decl(x) != ty_decl(y)) return false;
    }
    return true;
}

static bool is_endless(const Look *l, const Ty *t, uint32_t high) {
    if (!t->as.nominal.arg_count || ty_wrapped(l->cx, t)) return false;
    uint32_t seen = 0;
    for (const Look *up = l; up && up->in; up = up->around) {
        if (up->height < high && begins_alike(up->in, t) && ++seen >= 2u) return true;
    }
    return false;
}

static TlClass class_of_nominal(const Look *l, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return reference;
    if (d->kind != DCL_STRUCT && d->kind != DCL_ENUM) return not_known;
    TlClass k = in_memory;
    if (!(d->flags & DCL_F_RAW_LAYOUT) && !may_change(l, d)) {
        const Look inside = {l->cx, l->sig, l->outside, l, t, height(l->cx, t)};
        if (is_endless(l, t, inside.height)) return not_known;
        k = d->kind == DCL_STRUCT ? class_of_struct(&inside, t, d) : class_of_enum(&inside, t, d);
    }
    if (!k.known) return not_known;
    if ((d->flags & DCL_F_NONCOPYABLE) && !settle_copying(l, t, &k)) return not_known;
    k.single_ref = false;
    return k;
}

/* ---- Everything else ---- */

bool tl_is_error_box(OneCx *cx, const Ty *t) {
    if (!ty_is(t, TY_EXIST) || t->as.exist.superclass || t->as.exist.any_object) return false;
    const Dcl *error = dcl_known(cx, DCL_K_ERROR);
    bool found = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (p == error) found = true;
        else if (!(p->flags & DCL_F_MARKER)) return false;
    }
    return found && error;
}

/* A class existential is a reference and one witness table for each protocol that has one. */
static TlClass class_of_exist(const Look *l, const Ty *t) {
    if (tl_is_error_box(l->cx, t)) return counted;
    TlClass k = in_memory;
    if (t->as.exist.inverses) return settle_copying(l, t, &k) ? k : not_known;
    if (!t->as.exist.any_object && !t->as.exist.superclass) return in_memory;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        if (!(t->as.exist.protos[i]->flags & (DCL_F_MARKER | DCL_F_OBJC))) return counted;
    }
    return reference;
}

/* What an opaque or opened type demands is said by its declaration or existential, and so is what its members must have. */
bool tl_needs_sig(const Ty *t) {
    if (!(t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return false;
    while (ty_is(t, TY_ASSOC)) t = t->as.assoc.base;
    if (ty_is(t, TY_OPAQUE)) return false;
    if (ty_is(t, TY_OPENED)) return (t->as.opened.exist->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)) != 0;
    return true;
}

/* Types that stand for others: parameters, associated, opaque and opened types, pack elements. */
static TlClass class_of_abstract(const Look *l, const Ty *t) {
    OneCx *cx = l->cx;
    if (!l->sig && tl_needs_sig(t)) return not_known;
    if (ty_is_class(cx, t, l->sig)) return reference;
    TlClass k = in_memory;
    const Conf *found;
    const Dcl *bits = dcl_known(cx, DCL_K_BITWISE_COPYABLE);
    if (bits && ty_conforms(cx, t, bits, l->sig, &found) == TY_YES) return bits_in_memory;
    return settle_copying(l, t, &k) ? k : not_known;
}

static TlClass class_of_function(TyRep rep) {
    if (rep == TY_REP_THIN || rep == TY_REP_C) return trivial;
    return rep == TY_REP_BLOCK ? reference : counted;
}

static TlClass class_of_lowered_function(IrRep rep) {
    if (rep == IR_REP_THICK) return counted;
    return rep == IR_REP_BLOCK ? reference : trivial;
}

static TlClass class_of_tuple(const Look *l, const Ty *t) {
    TlClass all = trivial;
    for (uint32_t i = 0; i < t->as.tuple.count && all.known; i++) add_part(&all, class_of(l, t->as.tuple.elems[i].type));
    return all;
}

static TlClass work_out(const Look *l, const Ty *t) {
    switch (t->kind) {
    case TY_BUILTIN: return class_of_builtin(t->as.builtin);
    case TY_NOMINAL: return class_of_nominal(l, t);
    case TY_TUPLE: return class_of_tuple(l, t);
    case TY_FUNC: return class_of_function(t->as.func.rep);
    case TY_LFUNC: return class_of_lowered_function(t->as.lfunc->rep);
    case TY_METATYPE:
    case TY_EXIST_META: return trivial;
    case TY_EXIST: return class_of_exist(l, t);
    case TY_PARAM:
    case TY_ASSOC:
    case TY_OPAQUE:
    case TY_OPENED:
    case TY_PACK_ELEMENT: return class_of_abstract(l, t);
    case TY_PACK:
    case TY_PACK_EXPANSION:
    case TY_BLOCK_STORAGE: return in_memory;
    case TY_SELF: return reference;
    case TY_REF: return class_of_ref(l, t->as.ref.kind, t->as.ref.type);
    case TY_ERROR_BOX: return class_of(l, t->as.inner);
    case TY_INTEGER:
    case TY_UNKNOWN:
    case TY_KIND_COUNT: break;
    }
    return not_known;
}

/* `struct A { var b: B }` and `struct B { var a: A }` is an error in the source; here it only must not run forever. */
static const TlClass being_worked_out;

static TlClass class_of(const Look *l, const Ty *t) {
    if (!ty_known(t)) return not_known;
    if (l->sig && (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) {
        const Ty *reduced = ty_reduce(l->cx, t, l->sig);
        if (ty_known(reduced)) t = reduced;
    }
    if (!tl_may_keep(t)) return work_out(l, t);
    TlKey key = {l->outside ? TL_KEY_CLASS_OUTSIDE : TL_KEY_CLASS, t, ty_is_dependent(t) ? l->sig : NULL, NULL, NULL};
    bool known;
    const void **place = tl_remember(l->cx, key, &known);
    if (known) return *(const TlClass *)*place;
    *place = &being_worked_out;
    TlClass k = work_out(l, t);
    TlClass *kept = ONE_NEW(l->cx->module->arena, TlClass);
    *kept = k;
    *tl_remember(l->cx, key, &known) = kept;
    return k;
}

TlClass tl_class(OneCx *cx, const Ty *lowered, const GenSig *sig) {
    const Look l = {.cx = cx, .sig = sig};
    return class_of(&l, lowered);
}

TlClass tl_class_outside(OneCx *cx, const Ty *t, const GenSig *sig) {
    const Look l = {.cx = cx, .sig = sig, .outside = cx->options->evolution};
    return class_of(&l, t);
}
