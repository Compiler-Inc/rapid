/*
 * gate_expected.c: what each file of the module has to define for the others and for other modules, from the declarations
 * alone. Every rule here was measured on objects of the stock compiler; it knows nothing of how our own objects are made.
 */
#include "gate_expected.h"

const char gate_private_in_table[] = "private function in a table";

/* ---- The list ---- */

struct GateIndex {
    ONE_VEC(GateSymbol) items;     /* those of one file stand together */
    uint32_t *first;               /* file_count + 1: where the files start */
    OneRefusals *unknown;          /* for each file, what could not be told about its own symbols */
    bool any_unknown;
    uint32_t *slots, slot_mask;    /* number of the item + 1, by name */
};

typedef struct Gx {
    OneCx *cx;
    Arena *arena;                  /* of the module */
    GateIndex *index;
    uint32_t file;
    const Dcl *entry;              /* the @main type */
} Gx;

static uint32_t hash_name(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) h = (h ^ (uint8_t)*s++) * 1099511628211ull;
    return (uint32_t)(h ^ h >> 32);
}

static uint32_t *slot_of(const GateIndex *g, const char *symbol) {
    uint32_t at = hash_name(symbol) & g->slot_mask;
    while (g->slots[at] && strcmp(g->items.items[g->slots[at] - 1u].symbol, symbol)) at = (at + 1u) & g->slot_mask;
    return &g->slots[at];
}

static void grow_slots(Gx *x) {
    GateIndex *g = x->index;
    uint32_t cap = g->slot_mask ? (g->slot_mask + 1u) * 2u : 256u;
    g->slots = ONE_NEW_N(x->arena, uint32_t, cap);
    g->slot_mask = cap - 1u;
    for (uint32_t i = 0; i < g->items.count; i++) *slot_of(g, g->items.items[i].symbol) = i + 1u;
}

static void unknown(Gx *x, const Dcl *d, const char *what) {
    const char *why = d ? dcl_why(x->cx, d) : NULL;
    (void)one_refuse(x->cx, ONE_OBJECT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, d ? d->loc : one_no_loc(),
                     "it is not known what other files expect: %s%s%s", what, why ? ": " : "", why ? why : "");
}

/* A name may be promised twice, by a function that is also in a vtable: the first promise holds. */
static void promise_since(Gx *x, const Dcl *d, const char *symbol, IrLinkage linkage, GateKind kind, const char *what,
                          uint32_t since) {
    if (!symbol) {
        unknown(x, d, what);
        return;
    }
    GateIndex *g = x->index;
    if (!g->slots || g->items.count >= g->slot_mask / 2u) grow_slots(x);
    uint32_t *slot = slot_of(g, symbol);
    if (*slot) return;
    *ONE_PUSH(x->arena, &g->items) = (GateSymbol){symbol, linkage, kind, x->file, what, since};
    *slot = g->items.count;
}

static void promise(Gx *x, const Dcl *d, const char *symbol, IrLinkage linkage, GateKind kind, const char *what) {
    promise_since(x, d, symbol, linkage, kind, what, linkage == IR_PUBLIC ? sym_since(x->cx, d) : 0);
}

/* ---- Attributes and access ---- */

static const AstAttr *attr_of(const Dcl *d, const char *name) {
    const AstAttrList *list = d->kind == DCL_ACCESSOR ? (d->acc_ast ? &d->acc_ast->attrs : NULL)
                                                      : (d->ast ? &d->ast->attrs : NULL);
    for (uint32_t i = 0; list && i < list->count; i++) {
        StrView s = list->items[i].name;
        if (s.len && s.ptr[0] == '@') s = sv_make(s.ptr + 1, s.len - 1u);
        if (sv_eq_cstr(s, name)) return &list->items[i];
    }
    return NULL;
}

static const Dcl *storage_of(const Dcl *d) { return d->kind == DCL_ACCESSOR && d->parent ? d->parent : d; }
static bool visible(const Dcl *d) { return d->access >= DCL_INTERNAL; }
static bool is_public(const Gx *x, const Dcl *d) {
    if (dcl_is_local(d) || d->access <= DCL_FILEPRIVATE) return false;
    if (d->access >= DCL_PACKAGE) return true;
    const Dcl *s = storage_of(d);
    const uint64_t pub_mods = MOD_PUBLIC | MOD_OPEN;
    const uint64_t less_mods = MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE;
    const bool written_pub = s->ast && ((s->ast->mods & pub_mods) ||
        (!(s->ast->mods & less_mods) && s->parent && s->parent->kind == DCL_EXTENSION &&
         s->parent->ast && (s->parent->ast->mods & pub_mods)));
    bool opened = attr_of(d, "usableFromInline") || attr_of(s, "usableFromInline") ||
                  attr_of(d, "_alwaysEmitIntoClient") || attr_of(s, "_alwaysEmitIntoClient") || written_pub;
    if (d->kind == DCL_ACCESSOR && d->access < d->parent->access) opened = false;
    const bool follows = s->kind == DCL_CASE || s->kind == DCL_DEINIT || s->kind == DCL_ASSOC ||
                         (s->parent && s->parent->kind == DCL_PROTOCOL);
    if (!opened && !follows) return false;
    const Dcl *type = dcl_nominal(x->cx, s);
    if (type == d) type = d->parent ? dcl_nominal(x->cx, d->parent) : NULL;
    return type ? is_public(x, type) : opened;
}

/* What modules of other packages may name too: they compile default arguments and initial values for themselves, those
 * of the same package call ours. */
static bool is_api(const Gx *x, const Dcl *d) {
    while (d && d->access < DCL_PUBLIC) {
        if (!attr_of(storage_of(d), "usableFromInline")) return false;
        d = dcl_nominal(x->cx, d);
    }
    return true;
}

/* What the module keeps to itself; a test build shows all of it. */
static IrLinkage inner_linkage(const Gx *x) { return x->cx->options->testable ? IR_PUBLIC : IR_HIDDEN; }

static IrLinkage linkage_of(const Gx *x, const Dcl *d) {
    if ((attr_of(d, "_alwaysEmitIntoClient") || attr_of(storage_of(d), "_alwaysEmitIntoClient")) &&
        (is_public(x, d) || x->cx->options->testable)) return IR_PUBLIC_NON_ABI;
    return is_public(x, d) ? IR_PUBLIC : inner_linkage(x);
}

/* ---- Names that sym.h does not have ---- */

/* `type` as it stands in symbols, without the arguments of a generic one, and `suffix`: "$s1M3BoxC" "Mn". */
static const char *type_part(Gx *x, const Dcl *type, const char *suffix) {
    const Ty bare = {.kind = TY_NOMINAL, .as.nominal = {.decl = type}};
    const char *accessor = sym_metadata_access(x->cx, &bare);
    size_t n = accessor ? strlen(accessor) : 0;
    if (n < 3 || strcmp(accessor + n - 2, "Ma")) return NULL;
    return one_printf(x->arena, "%.*s%s", (int)(n - 2), accessor, suffix);
}

/* From its getter: "...vg" "...vpMV", "...vgZ" "...vpZMV", also for a subscript. */
static const char *property_descriptor(Gx *x, const char *getter) {
    size_t n = getter ? strlen(getter) : 0;
    if (n < 5 || strncmp(getter, "$s", 2)) return NULL;
    bool is_static = getter[n - 1] == 'Z';
    if (is_static) n--;
    if (getter[n - 1] != 'g') return NULL;
    return one_printf(x->arena, "%.*sp%sMV", (int)(n - 1), getter, is_static ? "Z" : "");
}

/* ---- Functions ---- */

static const char *promise_entry(Gx *x, const Dcl *d, TlFuncRef ref, IrLinkage linkage, const char *what) {
    const char *symbol = sym_func(x->cx, ref);
    promise(x, d, symbol, linkage, GATE_FUNCTION, what);
    if (symbol && (d->flags & DCL_F_ASYNC))
        promise(x, d, sym_async_pointer(x->cx, symbol), linkage, GATE_RECORD, "async function pointer");
    return symbol;
}

/* The function that makes a default value is there for each client that leaves the argument out: a copy in each, but one
 * in the module for all clients inside the package. */
static void default_arguments(Gx *x, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (dcl_default_owner(x->cx, d) != d) return;
    if (!dcl_params(x->cx, d, &params, &count)) {
        unknown(x, d, "parameters");
        return;
    }
    IrLinkage linkage = is_api(x, d) ? IR_PUBLIC_NON_ABI : linkage_of(x, d);
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].def != DCL_DEF_GENERATOR) continue;
        TlFuncRef ref = {.decl = d, .entry = TL_ENTRY_DEFAULT_ARG, .index = i};
        promise(x, d, sym_func(x->cx, ref), linkage, GATE_FUNCTION, "default argument");
    }
}

static void opaque_result(Gx *x, const Dcl *d) {
    if (dcl_opaque_count(x->cx, d))
        promise(x, d, sym_opaque_descriptor(x->cx, d, 0), linkage_of(x, d), GATE_RECORD, "opaque type descriptor");
}

/* Non-exported `@_specialize` is an optimization hint with no cross-file symbol; `exported: true` is not yet measured. */
static bool is_exported_specialize(const AstAttr *a) {
    static const char word[] = "exported";
    const size_t wlen = sizeof(word) - 1;
    for (size_t i = 0; i + wlen <= a->raw_args.len; i++)
        if (memcmp(a->raw_args.ptr + i, word, wlen) == 0) return true;
    return false;
}

/* Forms of functions whose symbols were not measured. */
static bool is_unmeasured(Gx *x, const Dcl *d) {
    static const char *const attrs[] = {"backDeployed", "_backDeploy", "_objcImplementation", "implementation",
                                        "_dynamicReplacement", "specialized", "differentiable"};
    const AstAttr *spec = attr_of(d, "_specialize");
    if (spec && is_exported_specialize(spec)) {
        unknown(x, d, "an attribute that adds symbols");
        return true;
    }
    for (size_t i = 0; i < sizeof(attrs) / sizeof(*attrs); i++)
        if (attr_of(d, attrs[i])) {
            unknown(x, d, "an attribute that adds symbols");
            return true;
        }
    return false;
}

/* `@_silgen_name("f") func f()` only says that f is elsewhere. */
bool gate_declared_only(const Dcl *d) {
    return d->ast && d->ast->kind == DECL_FUNC && !d->ast->as.func_decl.has_body &&
           (attr_of(d, "_silgen_name") || attr_of(d, "_extern"));
}

static void function(Gx *x, const Dcl *d) {
    if (!visible(d) || is_unmeasured(x, d) || gate_declared_only(d)) return;
    promise_entry(x, d, (TlFuncRef){.decl = d}, linkage_of(x, d), "function");
    if (attr_of(d, "_cdecl") || attr_of(d, "c"))
        promise_entry(x, d, (TlFuncRef){.decl = d, .foreign = true}, linkage_of(x, d), "function for C");
    default_arguments(x, d);
    opaque_result(x, d);
}

/* Only a class has a second form, which a subclass calls; an init that hands over to another one has it for Objective-C. */
static void initializer(Gx *x, const Dcl *d) {
    if (!visible(d) || is_unmeasured(x, d)) return;
    const Dcl *type = dcl_nominal(x->cx, d);
    IrLinkage linkage = linkage_of(x, d);
    promise_entry(x, d, (TlFuncRef){.decl = d, .entry = TL_ENTRY_ALLOC}, linkage, "allocating init");
    const bool fills = !(d->flags & DCL_F_CONVENIENCE) || d->flags & DCL_F_OBJC;
    if (type && fills && (type->kind == DCL_ACTOR || type->kind == DCL_CLASS))
        promise_entry(x, d, (TlFuncRef){.decl = d, .entry = TL_ENTRY_INIT}, linkage, "init");
    default_arguments(x, d);
}

/* ---- Properties and subscripts ---- */

static bool has(uint32_t bits, DclAcc acc) { return (bits >> acc) & 1u; }

/* A non-final setter on a non-final class is seen by subclasses even when `private(set)` and `dynamic` (no vtable slot):
 * public on an open class, or under -enable-testing when the class is visible outside its file. */
static bool setter_seen_by_subclasses(const Gx *x, const Dcl *storage, const Dcl *d) {
    const Dcl *cls = storage->parent;
    if (!cls || cls->kind != DCL_CLASS || ((cls->flags | storage->flags | d->flags) & DCL_F_FINAL)) return false;
    if (cls->access == DCL_OPEN) return true;
    if (!x->cx->options->testable) return false;
    for (const Dcl *p = cls; p && p->kind != DCL_MODULE; p = p->parent)
        if (!visible(p)) return false;
    return true;
}

static const char *accessor(Gx *x, const Dcl *storage, DclAcc which) {
    static const char *const names[DCL_ACC_COUNT] = {
        [DCL_GET] = "getter", [DCL_SET] = "setter", [DCL_MODIFY] = "modify accessor", [DCL_READ] = "read accessor",
        [DCL_INIT_ACC] = "init accessor", [DCL_ADDRESS] = "addressor", [DCL_MUT_ADDRESS] = "mutable addressor",
        [DCL_BORROW] = "borrow accessor", [DCL_MUTATE] = "mutate accessor",
    };
    const Dcl *d = dcl_accessor(x->cx, storage, which);
    if (!d) {
        unknown(x, storage, names[which]);
        return NULL;
    }
    /* `private(set)`: the setter keeps to the module (unless subclasses can see it), and there is no modify accessor */
    if (!visible(d) && which != DCL_SET) return NULL;
    const bool shared_init = attr_of(storage, "usableFromInline") || attr_of(d, "inlinable");
    IrLinkage linkage = !visible(d) ? (setter_seen_by_subclasses(x, storage, d) ? IR_PUBLIC : IR_HIDDEN)
                      : which == DCL_INIT_ACC && !shared_init ? inner_linkage(x) : linkage_of(x, d);
    return promise_entry(x, d, (TlFuncRef){.decl = d}, linkage, names[which]);
}

/* Whether any value of the type can be copied; conditions do not count. */
static bool can_be_copied(Gx *x, const Dcl *type) {
    const DclConf *const *confs;
    uint32_t count;
    if (!(type->flags & DCL_F_NONCOPYABLE) || (type->kind != DCL_STRUCT && type->kind != DCL_ENUM)) return true;
    if (!dcl_conformances(x->cx, type, &confs, &count)) {
        unknown(x, type, "whether a type can be copied");
        return false;
    }
    for (uint32_t i = 0; i < count; i++)
        if (dcl_is_known(x->cx, confs[i]->proto, DCL_K_COPYABLE)) return true;
    return false;
}

/* Where the property is, its type can be copied: in `extension Optional where Wrapped: P` every Wrapped can be. */
static bool self_is_copied(Gx *x, const Dcl *d, const Dcl *type) {
    const Ty *self = dcl_self_type(x->cx, d->parent);
    const Dcl *copyable = dcl_known(x->cx, DCL_K_COPYABLE);
    const GenSig *sig;
    const Conf *how;
    if (copyable && ty_known(self) && dcl_sig(x->cx, d, &sig) && ty_conforms(x->cx, self, copyable, sig, &how) == TY_YES) return true;
    return can_be_copied(x, type);
}

static bool is_copied(Gx *x, const Dcl *d) {
    const Ty *type = dcl_type(x->cx, d);
    const Dcl *copyable = dcl_known(x->cx, DCL_K_COPYABLE);
    const GenSig *sig;
    const Conf *how;
    if (d->kind == DCL_SUBSCRIPT && ty_is(type, TY_FUNC)) type = type->as.func.result;
    TyAnswer a = copyable && ty_known(type) && dcl_sig(x->cx, d, &sig) ? ty_conforms(x->cx, type, copyable, sig, &how) : TY_CANNOT_TELL;
    if (a == TY_CANNOT_TELL) unknown(x, d, "whether a property can be copied");
    return a == TY_YES;
}

/* What a key path of another module needs: only for members that a key path can name. */
static bool has_descriptor(Gx *x, const Dcl *d, const DclStorage *s) {
    IrLinkage linkage = linkage_of(x, d);
    if (d->parent->kind == DCL_MODULE || d->parent->kind == DCL_PROTOCOL || s->get_mutating || (d->flags & DCL_F_OVERRIDE)) return false;
    if (linkage != IR_PUBLIC && linkage != IR_PUBLIC_NON_ABI) return false;    /* it is there without the getter too */
    if (d->flags & DCL_F_STATIC) return !(s->stored && d->parent->kind == DCL_EXTENSION) && is_copied(x, d);
    const Dcl *type = dcl_nominal(x->cx, d);
    return (!type || self_is_copied(x, d, type)) && is_copied(x, d);
}

static void accessors(Gx *x, const Dcl *d, const DclStorage *s) {
    const char *getter = NULL;
    for (DclAcc a = DCL_GET; a < DCL_ACC_COUNT; a++) {
        if (a == DCL_WILL_SET || a == DCL_DID_SET || !has(s->entry_points, a)) continue;
        const char *name = accessor(x, d, a);
        if (a == DCL_GET) getter = name;
    }
    if (getter && has_descriptor(x, d, s))
        promise(x, d, property_descriptor(x, getter), IR_PUBLIC, GATE_RECORD, "property descriptor");
}

static const AstPattern *first_name(const AstPattern *p) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    if (!p || p->kind != PAT_TUPLE) return p && p->kind == PAT_IDENT ? p : NULL;
    for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
        const AstPattern *found = first_name(p->as.tuple.elems[i].pat);
        if (found) return found;
    }
    return NULL;
}

static bool binds(const AstPattern *p, StrView name) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    if (!p) return false;
    if (p->kind == PAT_IDENT) return sv_eq(p->as.ident.name, name);
    for (uint32_t i = 0; p->kind == PAT_TUPLE && i < p->as.tuple.elem_count; i++)
        if (binds(p->as.tuple.elems[i].pat, name)) return true;
    return false;
}

static const AstPatternBinding *binding_of(const Dcl *d) {
    if (!d->ast || (d->ast->kind != DECL_VAR && d->ast->kind != DECL_LET)) return NULL;
    for (uint32_t i = 0; i < d->ast->as.var_decl.binding_count; i++)
        if (binds(d->ast->as.var_decl.bindings[i].pattern, d->name)) return &d->ast->as.var_decl.bindings[i];
    return NULL;
}

static const AstPattern *unwrap_single_pat(const AstPattern *p) {
    while (p) {
        if (p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        else if (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1 && !p->as.tuple.elems[0].label.len)
            p = p->as.tuple.elems[0].pat;
        else break;
    }
    return p;
}

/* `var x: T?` starts as nil, if it is written with the mark. One function makes the values of a whole pattern. */
static bool has_initial_value(const Dcl *d, const DclStorage *s) {
    const AstPatternBinding *b = binding_of(d);
    if (b) {
        const AstPattern *first = first_name(b->pattern);
        if (first && !sv_eq(first->as.ident.name, d->name)) return false;
        /* Tuple-destructured stored properties are initialized inline (lw_implicit_init.c skips vpfi). */
        const AstPattern *inner = unwrap_single_pat(b->pattern);
        if (!(d->flags & DCL_F_IMPLICIT) && b->init && !b->init_is_moved && inner && inner->kind != PAT_IDENT)
            return false;
    }
    if (s->init) return true;
    if (b && b->init_is_moved) return false;                /* the inits have it */
    const AstType *t = b ? b->type : NULL;
    return t && !(d->flags & DCL_F_LET) && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO);
}

/* Each init of the type runs it, in whatever file that init is: so it goes with the type, also for a private property. */
static void stored_member(Gx *x, const Dcl *d, const DclStorage *s) {
    const Dcl *type = d->parent;
    const GenSig *sig;
    if (!dcl_is_type(type) || !visible(type)) return;
    if (!dcl_value_replaced(d) && has_initial_value(d, s)) {
        bool frozen = (type->flags & DCL_F_FROZEN) && is_api(x, type);
        promise(x, d, sym_func(x->cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_STORED_INIT}),
                frozen ? IR_PUBLIC_NON_ABI : linkage_of(x, type), GATE_FUNCTION, "initial value of a property");
    }
    if ((type->kind != DCL_CLASS && type->kind != DCL_ACTOR) || !s->stored || !visible(d)) return;
    if (!dcl_sig(x->cx, type, &sig)) unknown(x, type, "generic parameters");
    else if (!sig) promise(x, d, sym_field_offset(x->cx, d), linkage_of(x, d), GATE_RECORD, "field offset");
}

static bool is_script(const Gx *x) { return !x->entry && one_is_script_file(x->cx->module, x->file); }

typedef enum Bytes { BYTES_UNKNOWN = 0, BYTES_NONE, BYTES_SOME } Bytes;
typedef struct TypeList { ONE_VEC(const Ty *) types; bool unknown; } TypeList;

/* Each type once, so that a type inside itself comes to an end too. */
static void also(Gx *x, TypeList *l, const Ty *t) {
    if (!ty_known(t)) l->unknown = true;
    for (uint32_t i = 0; i < l->types.count; i++)
        if (l->types.items[i] == t) return;
    if (ty_known(t)) *ONE_PUSH(x->arena, &l->types) = t;
}

static Bytes bytes_of_nominal(Gx *x, TypeList *l, const Dcl *d) {
    DclList parts;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR || (d->flags & DCL_F_RESILIENT)) return BYTES_SOME;
    if (dcl_foreign(x->cx, d)) return BYTES_UNKNOWN;
    if (d->kind == DCL_ENUM) return dcl_cases(x->cx, d, &parts) && parts.count > 1 ? BYTES_SOME : BYTES_UNKNOWN;
    /* Raw memory has no fields and yet a size. */
    if (d->kind != DCL_STRUCT || (d->flags & DCL_F_RAW_LAYOUT) || !dcl_fields(x->cx, d, &parts)) return BYTES_UNKNOWN;
    for (uint32_t i = 0; i < parts.count; i++) also(x, l, dcl_type(x->cx, parts.items[i]));
    return BYTES_NONE;
}

/* What the type itself says, without the parts it adds to the list. */
static Bytes bytes_of_type(Gx *x, TypeList *l, const Ty *t) {
    switch (t->kind) {
    case TY_NOMINAL: return bytes_of_nominal(x, l, t->as.nominal.decl);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) also(x, l, t->as.tuple.elems[i].type);
        return BYTES_NONE;
    case TY_BUILTIN: case TY_FUNC: case TY_EXIST: case TY_EXIST_META: case TY_SELF: case TY_REF: return BYTES_SOME;
    default: return BYTES_UNKNOWN;
    }
}

/* Most declarations say it without a layout: one part with bytes is enough. */
static Bytes bytes_of(Gx *x, const Ty *type) {
    TypeList l = {.unknown = false};
    also(x, &l, type);
    for (uint32_t i = 0; i < l.types.count; i++) {
        Bytes b = bytes_of_type(x, &l, l.types.items[i]);
        if (b == BYTES_SOME) return b;
        if (b == BYTES_UNKNOWN) l.unknown = true;
    }
    if (!l.unknown) return BYTES_NONE;
    const Ty *held = ty_known(type) ? tl_lower(x->cx, type, tl_exact()) : NULL;
    const TlInfo *info = held ? tl_info(x->cx, held, NULL) : NULL;
    if (!info || !info->is.known) return BYTES_UNKNOWN;
    return info->fixed && !info->size ? BYTES_NONE : BYTES_SOME;
}

/* Memory of its own that lives as long as the program; none for a value without bytes. A script fills its variables from
 * top to bottom. */
static void global(Gx *x, const Dcl *d) {
    IrLinkage linkage = linkage_of(x, d);
    IrLinkage data = x->cx->options->evolution && linkage == IR_PUBLIC && !attr_of(d, "_silgen_name")
                         ? IR_PRIVATE : linkage;
    Bytes bytes = bytes_of(x, dcl_type(x->cx, d));
    if (bytes == BYTES_UNKNOWN) unknown(x, d, "whether a global variable has any bytes");
    else if (bytes == BYTES_SOME) promise(x, d, sym_global(x->cx, d), data, GATE_STORAGE, "global variable");
    if (d->parent->kind != DCL_MODULE || !is_script(x))
        promise(x, d, sym_global_addressor(x->cx, d), linkage, GATE_FUNCTION, "addressor of a global variable");
}

static void storage(Gx *x, const Dcl *d) {
    DclStorage s;
    if (!dcl_storage(x->cx, d, &s)) {
        unknown(x, d, "accessors of a property or subscript");
        return;
    }
    bool shared = d->parent->kind == DCL_MODULE || (d->flags & DCL_F_STATIC);
    if ((s.stored || dcl_has_init_accessor(d)) && !shared) stored_member(x, d, &s);
    if (!visible(d) || is_unmeasured(x, d)) return;
    if (s.stored && shared) global(x, d);
    accessors(x, d, &s);
    if (d->kind == DCL_SUBSCRIPT) default_arguments(x, d);
    opaque_result(x, d);
}

/* ---- Classes ---- */

/* Whether the Objective-C runtime makes and frees its objects. */
static bool has_objc_root(Gx *x, const Dcl *cls, bool *out) {
    *out = false;
    for (const Dcl *c = cls; c;) {
        const Ty *super;
        if (dcl_foreign(x->cx, c)) {
            *out = true;
            return true;
        }
        if (!dcl_superclass(x->cx, c, &super)) return false;
        if (!super) return true;
        if (super->kind != TY_NOMINAL) return false;
        c = super->as.nominal.decl;
    }
    return false;
}

/* Private functions with a slot are seen by the other files too: a subclass there has them in its own table. If the class
 * is open the subclass may be in another module, and every function in the table is public. An actor has no subclasses, but
 * its functions are seen by the module all the same; those of a final class are not. */
/* Method descriptors (Tq) are strong alt-entries inside the class descriptor (Mn), never weak definitions.
 * Both the enclosing class chain and the member must be publicly visible (or `@_alwaysEmitIntoClient` / `@usableFromInline`). */
static bool is_descriptor_public(const Gx *x, const Dcl *cls, const Dcl *func) {
    const bool client = attr_of(func, "_alwaysEmitIntoClient") || attr_of(storage_of(func), "_alwaysEmitIntoClient");
    if (!is_public(x, func) && !client) return false;
    for (const Dcl *p = cls; p && p->kind != DCL_MODULE;) {
        if (p->kind == DCL_EXTENSION) {
            p = dcl_nominal(x->cx, p);
            continue;
        }
        if (p->kind == DCL_FUNC || p->kind == DCL_VAR || p->kind == DCL_SUBSCRIPT) return false;
        if (!is_public(x, p)) return false;
        p = p->parent;
    }
    return true;
}

static IrLinkage descriptor_linkage(const Gx *x, const Dcl *cls, const Dcl *func) {
    return is_descriptor_public(x, cls, func) ? IR_PUBLIC : inner_linkage(x);
}

static void vtable(Gx *x, const Dcl *cls) {
    const bool open = cls->access == DCL_OPEN, final = (cls->flags & DCL_F_FINAL) != 0;
    const IrLinkage of_private = open ? IR_PUBLIC : cls->kind == DCL_ACTOR ? IR_HIDDEN : inner_linkage(x);
    const DclSlot *slots;
    uint32_t count;
    if (!dcl_vtable(x->cx, cls, &slots, &count)) {
        unknown(x, cls, "the table of a class");
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        const DclSlot *s = &slots[i];
        if (s->removed || !s->func || dcl_nominal(x->cx, s->func) != cls) continue;
        const bool seen = visible(s->func);
        if (seen && s->new_slot)
            promise(x, s->func, sym_method_descriptor(x->cx, s->func, s->allocating), descriptor_linkage(x, cls, s->func),
                    GATE_RECORD, "method descriptor");
        if (s->new_slot && x->cx->options->evolution && dcl_has_resilient_metadata(x->cx, cls) &&
            !((s->func->flags | storage_of(s->func)->flags) & DCL_F_DYNAMIC) && is_descriptor_public(x, cls, s->func)) {
            const char *dispatch = sym_dispatch_thunk(x->cx, s->func, s->allocating);
            promise(x, s->func, dispatch, IR_PUBLIC, GATE_FUNCTION, "method dispatch thunk");
            if (dispatch && (s->func->flags & DCL_F_ASYNC))
                promise(x, s->func, sym_async_pointer(x->cx, dispatch), IR_PUBLIC, GATE_RECORD, "async dispatch pointer");
        }
        if (seen ? !open || linkage_of(x, s->func) == IR_PUBLIC_NON_ABI : final) continue;
        TlFuncRef ref = {.decl = s->func, .entry = s->allocating ? TL_ENTRY_ALLOC : TL_ENTRY_SELF};
        promise_entry(x, s->func, ref, of_private, seen ? "function in a table" : gate_private_in_table);
    }
}

/* In a generic class a property has a variable until the arguments decide how large one is, here or in a superclass that
 * is laid out here; one without a size always has. Behind an Objective-C root, any open field keeps the runtime sliding
 * all non-empty ones, so none of them gets a variable. `promised`: those of this class count, not only what they decide. */
static bool offsets(Gx *x, const Ty *self, const GenSig *sig, bool objc, bool promised, bool *open) {
    const Dcl *cls = ty_decl(self);
    const Ty *super = ty_superclass(x->cx, self, sig);
    DclList fields;
    if (!cls || (super && !ty_known(super)) || !dcl_fields(x->cx, cls, &fields)) return false;
    const Dcl *up = super ? ty_decl(super) : NULL;
    const bool stops = !up || dcl_foreign(x->cx, up) || (dcl_has_resilient_metadata(x->cx, up) && dcl_module_of(up) != dcl_this_module(x->cx));
    if (!stops && !offsets(x, super, sig, objc, false, open)) return false;
    *open |= stops && up && !dcl_foreign(x->cx, up) && (super->flags & (TY_HAS_PARAM | TY_HAS_ASSOC));
    bool *empty = promised && objc && fields.count ? ONE_NEW_N(x->cx->scratch, bool, fields.count) : NULL;
    for (uint32_t i = 0; i < fields.count; i++) {
        const Dcl *d = fields.items[i];
        const Ty *type = ty_of_member(x->cx, self, d, sig);
        const Ty *held = tl_field_type(x->cx, self, d, sig);
        const TlInfo *info = ty_known(held) ? tl_info(x->cx, held, sig) : NULL;
        if (!info || !info->is.known) return false;
        *open |= !info->fixed && (type->flags & (TY_HAS_PARAM | TY_HAS_ASSOC));
        const bool is_empty = info->fixed && !info->size;
        if (empty) empty[i] = is_empty;
        else if (promised && visible(d) && (!*open || is_empty))
            promise(x, d, sym_field_offset(x->cx, d), linkage_of(x, d), GATE_RECORD, "field offset");
    }
    for (uint32_t i = 0; empty && i < fields.count; i++) {
        const Dcl *d = fields.items[i];
        if (visible(d) && (!*open || empty[i]))
            promise(x, d, sym_field_offset(x->cx, d), linkage_of(x, d), GATE_RECORD, "field offset");
    }
    return true;
}

static void generic_offsets(Gx *x, const Dcl *cls, const GenSig *sig, bool objc) {
    const Ty *self = dcl_self_type(x->cx, cls);
    bool open = false;
    if (!self || !offsets(x, self, sig, objc, true, &open)) unknown(x, cls, "the fields of a class");
}

/* NULL: the type has none, or that is not known and noted. */
static const Dcl *deinit_of(Gx *x, const Dcl *type) {
    DclList members;
    if (!dcl_members(x->cx, type, &members)) {
        unknown(x, type, "whether a type has a deinit");
        return NULL;
    }
    for (uint32_t i = 0; i < members.count; i++)
        if (members.items[i]->kind == DCL_DEINIT) return members.items[i];
    return NULL;
}

static void promise_deinit(Gx *x, const Dcl *deinit, TlEntry entry, IrLinkage linkage, const char *what) {
    promise(x, deinit, sym_func(x->cx, (TlFuncRef){.decl = deinit, .entry = entry}), linkage, GATE_FUNCTION, what);
}

static void class_parts(Gx *x, const Dcl *cls, const GenSig *sig) {
    IrLinkage linkage = linkage_of(x, cls);
    bool objc, late, generic = sig != NULL;
    if (!has_objc_root(x, cls, &objc) || !sym_is_linked_late(x->cx, cls, &late)) {
        unknown(x, cls, "the superclass");
        return;
    }
    const Dcl *deinit = deinit_of(x, cls);
    if (deinit) {
        promise_deinit(x, deinit, TL_ENTRY_DEALLOC, linkage, "deallocating deinit");
        if (!objc) promise_deinit(x, deinit, TL_ENTRY_DESTROY, linkage, "deinit");
        if (deinit->flags & DCL_F_ISOLATED_DEINIT) promise_deinit(x, deinit, TL_ENTRY_ISOLATED_DEALLOC, linkage, "isolated deinit");
    } else {
        unknown(x, cls, "the deinit of a class");
    }
    const bool changes = sym_may_change_above(x->cx, cls);
    const bool evolves = x->cx->options->evolution && dcl_has_resilient_metadata(x->cx, cls);
    if (changes || evolves)
        promise(x, cls, type_part(x, cls, "Mo"), linkage, GATE_RECORD, "bounds of the metadata");
    if (evolves) promise(x, cls, type_part(x, cls, "Mu"), linkage, GATE_FUNCTION, "method lookup function");
    if (changes && !generic) promise(x, cls, sym_class_stub(x->cx, cls), linkage, GATE_RECORD, "stub of a class");
    if (!generic && !objc) promise(x, cls, type_part(x, cls, "Mm"), linkage, GATE_RECORD, "metaclass");
    if (!generic && objc) {
        const char *name = sym_objc_class(x->cx, cls), *plain = name ? strstr(name, "CLASS_$_") : NULL;
        if (!late) promise(x, cls, name, linkage, GATE_RECORD, "Objective-C class");
        promise(x, cls, plain ? one_printf(x->arena, "OBJC_METACLASS_$_%s", plain + 8) : NULL, linkage, GATE_RECORD,
                "Objective-C metaclass");
    }
    if (generic) generic_offsets(x, cls, sig, objc);
    vtable(x, cls);
}

/* ---- Conformances ---- */

typedef enum Table { TABLE_UNKNOWN = 0, TABLE_NONE, TABLE_FIXED } Table;

static bool states(const GenSig *sig, const GenReq *r) {
    for (uint32_t i = 0; sig && i < sig->req_count; i++)
        if (sig->reqs[i].kind == r->kind && sig->reqs[i].subject == r->subject && sig->reqs[i].proto == r->proto) return true;
    return false;
}

/* A condition `T: P` puts the table of P into this one. `T == Int`, `T: AnyObject` and `T: SomeClass` put nothing there. */
static Table table_of_conditions(Gx *x, const DclConf *conf) {
    const GenSig *type_sig;
    if (!conf->conditional) return TABLE_FIXED;
    if (!conf->sig || !dcl_sig(x->cx, conf->type, &type_sig)) return TABLE_UNKNOWN;
    for (uint32_t i = 0; i < conf->sig->req_count; i++) {
        const GenReq *r = &conf->sig->reqs[i];
        if (r->kind == GEN_CONFORMS && !(r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) && !states(type_sig, r)) return TABLE_NONE;
    }
    return TABLE_FIXED;
}

/* Whether the witness table of a generic type is the same for all arguments, so that others can use it as it is. */
static Table fixed_table(Gx *x, const DclConf *conf) {
    const DclReq *reqs;
    uint32_t count;
    if (conf->proto->flags & DCL_F_RESILIENT) return TABLE_NONE;
    Table conditions = table_of_conditions(x, conf);
    if (conditions != TABLE_FIXED) return conditions;
    if (!dcl_requirements(x->cx, conf->proto, &reqs, &count)) return TABLE_UNKNOWN;
    for (uint32_t i = 0; i < count; i++) {
        if (reqs[i].kind == DCL_REQ_ASSOC_TYPE) {
            DclWitness w;
            const Ty *t = dcl_witness(x->cx, conf, reqs[i].decl, &w) && w.decl ? dcl_type(x->cx, w.decl) : NULL;
            if (!t || !ty_known(t)) return TABLE_UNKNOWN;
            /* An alias on the generic type may be fixed by the extension.
             * Only parameters left in its witness require a table pattern. */
            t = ty_subst(x->cx, t, w.subs, conf->sig);
            if (!ty_known(t)) return TABLE_UNKNOWN;
            t = ty_reduce(x->cx, t, conf->sig);
            if (!ty_known(t)) return TABLE_UNKNOWN;
            if (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)) return TABLE_NONE;
        } else if (reqs[i].kind == DCL_REQ_BASE) {
            const DclConf *base;
            if (!dcl_find_conformance(x->cx, conf->type, reqs[i].proto, &base)) return TABLE_UNKNOWN;
            if (!base) {
                /* An inherited requirement can use the table of a specialized superclass. */
                if (conf->type->kind != DCL_CLASS) return TABLE_UNKNOWN;
                const Conf *parent;
                const Ty *self = dcl_self_type(x->cx, conf->type);
                if (!ty_known(self) ||
                    ty_conforms(x->cx, self, reqs[i].proto, conf->sig, &parent) != TY_YES ||
                    !parent || parent->kind != CONF_INHERITED) return TABLE_UNKNOWN;
                while (parent && parent->kind == CONF_INHERITED) parent = parent->base;
                if (!parent || parent->kind != CONF_CONCRETE || !parent->stated) return TABLE_UNKNOWN;
                base = parent->stated;
            }
            Table t = fixed_table(x, base);
            if (t != TABLE_FIXED) return t;
        }
    }
    return TABLE_FIXED;
}

static void conformance(Gx *x, const DclConf *conf) {
    const Dcl *type = conf->type, *proto = conf->proto;
    const GenSig *sig;
    if (!visible(type) || !visible(proto) || (proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) || dcl_foreign(x->cx, proto)) return;
    IrLinkage linkage = linkage_of(x, type) == IR_PUBLIC && linkage_of(x, proto) == IR_PUBLIC ? IR_PUBLIC : inner_linkage(x);
    const uint32_t since = linkage == IR_PUBLIC ? sym_conformance_since(x->cx, conf) : 0;
    promise_since(x, conf->where, sym_conformance(x->cx, conf), linkage, GATE_RECORD, "conformance descriptor", since);
    if (proto->flags & DCL_F_RESILIENT) return;                 /* the runtime completes the table */
    if (!dcl_sig(x->cx, type, &sig)) {
        unknown(x, conf->where, "generic parameters");
        return;
    }
    Table table = sig ? fixed_table(x, conf) : TABLE_FIXED;
    if (table == TABLE_UNKNOWN) unknown(x, conf->where, "whether a witness table depends on generic arguments");
    if (table == TABLE_FIXED) {
        const char *wt = sym_witness_table(x->cx, conf);
        size_t n = wt ? strlen(wt) : 0;
        /* A witness table pattern (Wp) is private to the object; only concrete tables (WP) are exported. */
        if (!(n >= 2 && wt[n - 2] == 'W' && wt[n - 1] == 'p'))
            promise_since(x, conf->where, wt, linkage, GATE_RECORD, "witness table", since);
    }
}

/* Those that `where`, a type or an extension, states. */
static void conformances(Gx *x, const Dcl *where) {
    const Dcl *type = where->kind == DCL_EXTENSION ? dcl_nominal(x->cx, where) : where;
    const DclConf *const *list;
    uint32_t count;
    if (!type) {
        unknown(x, where, "the type of an extension");
        return;
    }
    if (type->kind == DCL_PROTOCOL) return;
    if (!dcl_conformances(x->cx, type, &list, &count)) {
        unknown(x, where, "conformances of a type");
        return;
    }
    for (uint32_t i = 0; i < count; i++)
        if (list[i]->where == where) conformance(x, list[i]);
}

/* ---- Types ---- */

static const Dcl *static_main(Gx *x, const Dcl *type) {
    DclList found;
    if (!dcl_lookup(x->cx, type, sv_from_cstr("main"), &found)) return NULL;
    for (uint32_t i = 0; i < found.count; i++)
        if (found.items[i]->kind == DCL_FUNC && (found.items[i]->flags & DCL_F_STATIC)) return found.items[i];
    return NULL;
}

/* `@main struct A` gets a function `$main` that calls A.main, its own or that of a protocol, and is called by `main`. */
static void entry_point(Gx *x, const Dcl *type) {
    const DclConf *const *list;
    uint32_t count;
    promise(x, type, one_entry_name(x->cx->options), IR_PUBLIC, GATE_FUNCTION, "start of the program");
    const Dcl *start = static_main(x, type);
    if (!start && dcl_conformances(x->cx, type, &list, &count))
        for (uint32_t i = 0; i < count && !start; i++) start = static_main(x, list[i]->proto);
    const char *plain = type_part(x, type, "");
    if (!start || !plain || strstr(plain, "main")) {     /* a repeated word would be written another way */
        unknown(x, type, "the start of the program");
        return;
    }
    bool async = (start->flags & DCL_F_ASYNC) != 0;
    const char *name = one_printf(x->arena, "%s5$mainyy%s%sFZ", plain, async ? "Ya" : "",
                                  start->flags & DCL_F_THROWS ? "K" : "");
    promise(x, type, name, inner_linkage(x), GATE_FUNCTION, "static $main");
    if (async) promise(x, type, sym_async_pointer(x->cx, name), inner_linkage(x), GATE_RECORD, "async function pointer");
}

static void members_of(Gx *x, const Dcl *type_or_ext);

static void type(Gx *x, const Dcl *d) {
    const GenSig *sig;
    if (!dcl_sig(x->cx, d, &sig)) {
        unknown(x, d, "generic parameters");
        return;
    }
    if (visible(d) && !is_unmeasured(x, d)) {
        IrLinkage linkage = linkage_of(x, d);
        promise(x, d, type_part(x, d, "Ma"), linkage, GATE_FUNCTION, "metadata accessor");
        promise(x, d, type_part(x, d, "Mn"), linkage, GATE_RECORD, "type descriptor");
        if (!sym_has_pattern(x->cx, d)) promise(x, d, sym_metadata(x->cx, d), linkage, GATE_RECORD, "metadata");
        if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) {
            class_parts(x, d, sig);
        } else {
            const Dcl *deinit = deinit_of(x, d);
            if (deinit) promise_deinit(x, deinit, TL_ENTRY_DEALLOC, linkage, "deinit of a value");
        }
        if (d->kind == DCL_ENUM && x->cx->options->evolution && !dcl_promises_layout(d)) {
            DclList cases;
            if (!dcl_cases(x->cx, d, &cases)) unknown(x, d, "the cases of an enum");
            else for (uint32_t i = 0; i < cases.count; i++)
                promise(x, cases.items[i], sym_enum_case(x->cx, cases.items[i]), linkage, GATE_RECORD, "enum case number");
        }
        if (d->flags & DCL_F_MAIN) entry_point(x, d);
    }
    conformances(x, d);
    members_of(x, d);
}

static void protocol(Gx *x, const Dcl *d) {
    static const char *const names[] = {
        [DCL_REQ_BASE] = "base conformance descriptor", [DCL_REQ_ASSOC_TYPE] = "associated type descriptor",
        [DCL_REQ_ASSOC_CONF] = "associated conformance descriptor",
    };
    const DclReq *reqs;
    uint32_t count;
    if (!visible(d) || (d->flags & (DCL_F_OBJC | DCL_F_MARKER))) return;
    IrLinkage linkage = linkage_of(x, d);
    const char *descriptor = sym_protocol(x->cx, d);
    size_t n = descriptor ? strlen(descriptor) : 0;
    promise(x, d, descriptor, linkage, GATE_RECORD, "protocol descriptor");
    if (!dcl_requirements(x->cx, d, &reqs, &count)) {
        unknown(x, d, "requirements of a protocol");
        return;
    }
    if (!count) return;
    promise(x, d, n > 2 ? one_printf(x->arena, "%.*sTL", (int)(n - 2), descriptor) : NULL, linkage, GATE_RECORD,
            "start of the requirements of a protocol");
    for (uint32_t i = 0; i < count; i++) {
        if (reqs[i].kind != DCL_REQ_FUNC) {
            promise(x, d, sym_requirement(x->cx, d, &reqs[i]), linkage, GATE_RECORD, names[reqs[i].kind]);
        } else if (x->cx->options->evolution) {
            const Dcl *method = reqs[i].decl;
            promise(x, method, sym_requirement(x->cx, d, &reqs[i]), linkage, GATE_RECORD, "requirement descriptor");
            promise_entry(x, method, (TlFuncRef){.decl = method, .entry = TL_ENTRY_DISPATCH}, linkage, "requirement dispatch thunk");
        }
    }
}

/* ---- Everything ---- */

static void declaration(Gx *x, const Dcl *d) {
    switch (d->kind) {
    case DCL_STRUCT:
    case DCL_ENUM:
    case DCL_CLASS:
    case DCL_ACTOR: type(x, d); return;
    case DCL_PROTOCOL: protocol(x, d); return;
    case DCL_EXTENSION:
        if (is_unmeasured(x, d)) return;
        conformances(x, d);
        members_of(x, d);
        return;
    case DCL_CASE: if (visible(d)) default_arguments(x, d); return;
    case DCL_FUNC: function(x, d); return;
    case DCL_INIT: initializer(x, d); return;
    case DCL_VAR:
    case DCL_SUBSCRIPT: storage(x, d); return;
    default: return;               /* names only */
    }
}

static void members_of(Gx *x, const Dcl *type_or_ext) {
    DclList members;
    if (!dcl_members(x->cx, type_or_ext, &members)) {
        unknown(x, type_or_ext, "members of a type");
        return;
    }
    for (uint32_t i = 0; i < members.count; i++) declaration(x, members.items[i]);
}

/* The type marked @main; only one of the module can be, at the top level. */
static const Dcl *entry_type(OneCx *cx) {
    for (uint32_t f = 0; f < cx->module->file_count; f++) {
        DclList list;
        if (!dcl_top_level(cx, f, &list)) continue;
        for (uint32_t i = 0; i < list.count; i++)
            if (list.items[i]->flags & DCL_F_MAIN) return list.items[i];
    }
    return NULL;
}

static void file_of_module(Gx *x) {
    DclList list;
    if (!dcl_top_level(x->cx, x->file, &list)) {
        unknown(x, NULL, "the declarations of a file");
        return;
    }
    if (is_script(x)) promise(x, NULL, one_entry_name(x->cx->options), IR_PUBLIC, GATE_FUNCTION, "start of the program");
    for (uint32_t i = 0; i < list.count; i++) declaration(x, list.items[i]);
}

/* What is not known about the symbols of one file refuses that file alone. Another one that needs such a symbol does not
 * find it in the index and is refused for that. */
static void keep_unknown(Gx *x, uint32_t mark) {
    OneRefusals *met = &x->cx->refusals;
    for (uint32_t i = mark; i < met->count; i++) *ONE_PUSH(x->arena, &x->index->unknown[x->file]) = met->items[i];
    x->index->any_unknown |= met->count > mark;
    met->count = mark;
}

static const GateIndex *build(OneCx *cx, Arena *arena) {
    Gx x = {.cx = cx, .arena = arena, .index = ONE_NEW(arena, GateIndex), .entry = entry_type(cx)};
    uint32_t files = cx->module->file_count;
    x.index->first = ONE_NEW_N(arena, uint32_t, files + 1u);
    x.index->unknown = ONE_NEW_N(arena, OneRefusals, files + 1u);
    grow_slots(&x);
    for (x.file = 0; x.file < files; x.file++) {
        const uint32_t mark = one_mark(cx);
        x.index->first[x.file] = x.index->items.count;
        file_of_module(&x);
        keep_unknown(&x, mark);                          /* also when a query refused and answered all the same */
    }
    x.index->first[files] = x.index->items.count;
    return x.index;
}

const GateIndex *gate_index(OneCx *cx) {
#ifdef ONE_MODULE_HAS_PROMISED     /* one.h: OneModule.promised, asked for in REVIEW_BUILDERS.md */
    /* only pipe_open and tests may fill it, in the arena of the module; the workers just read */
    OneModule *m = cx->module;
    if (!m->promised && cx->arena == m->arena) m->promised = build(cx, m->arena);
    return m->promised ? m->promised : build(cx, cx->arena);
#else
    return build(cx, cx->arena);   /* made again for each file: the workers may not share the arena of the module */
#endif
}

const GateSymbol *gate_find(const GateIndex *g, const char *symbol) {
    uint32_t at = *slot_of(g, symbol);
    return at ? &g->items.items[at - 1u] : NULL;
}

const GateSymbol *gate_symbols(const GateIndex *g, uint32_t *count, bool *all) {
    *count = g->items.count;
    *all = !g->any_unknown;
    return g->items.items;
}

bool gate_knows_all(const GateIndex *g) { return !g->any_unknown; }

bool gate_knows_file(OneCx *cx, const GateIndex *g, uint32_t file) {
    const OneRefusals *why = &g->unknown[file];
    for (uint32_t i = 0; i < why->count; i++) *ONE_PUSH(cx->arena, &cx->refusals) = why->items[i];
    return !why->count;
}

const GateSymbol *gate_of_file(const GateIndex *g, uint32_t file, uint32_t *count) {
    *count = g->first[file + 1u] - g->first[file];
    return g->items.items + g->first[file];
}

bool gate_expected(OneCx *cx, const GateSymbol **out, uint32_t *count) {
    return gate_required(cx, gate_index(cx), out, count);
}
