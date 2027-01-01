/* Which conformances need derived members, and where these belong. The contract is in conf_synth.h.
 *
 * One walk indexes every type, extension, type alias and comparison operator of the module, local ones included. Names
 * are then looked up as the language does it, from the innermost scope outwards. Whatever has more than one meaning, or
 * depends on a declaration that is not in the files, is "not known", and a type that needs it is refused. */

#include "conf_synth.h"
#include <string.h>

#define PASS "conformances"
#define MAX_DEPTH 64    /* of nested types and aliases; anything deeper is "not known" */

/* ---- Protocols of the standard library ---- */

enum {
    P_EQ, P_HASH, P_CMP, P_ITER, P_RAW, P_KEY, P_EN, P_DE, P_COUNT
};
#define BIT(p) (1u << (p))
#define ALL_BITS (BIT(P_COUNT) - 1u)
/* Extensions of the protocol supply members of Equatable or Hashable. */
#define EXOTIC BIT(P_COUNT)

const char *const conf_protocol_names[CONF_PROTOCOL_COUNT] = {
    "Equatable", "Hashable", "Comparable", "CaseIterable", "RawRepresentable", "CodingKey", "Encodable", "Decodable",
};

#define EH (BIT(P_EQ) | BIT(P_HASH))
#define COD (BIT(P_EN) | BIT(P_DE))

static bool same_name(StrView a, const char *b) {
    return sv_eq_cstr(a, b);
}

/* ---- Requirements ---- */

enum {
    R_EQ, R_LESS, R_HASH_INTO, R_HASH_VALUE, R_ALL_CASES, R_ALL_CASES_TYPE, R_RAW_TYPE, R_RAW_VALUE, R_RAW_INIT,
    R_KEY_STRING, R_KEY_INT, R_KEY_STRING_INIT, R_KEY_INT_INIT, R_ENCODE, R_DECODE, R_COUNT
};

const char *const conf_requirement_names[CONF_REQUIREMENT_COUNT] = {
    "==", "<", "hash(into:)", "hashValue", "allCases", "AllCases", "RawValue", "rawValue", "init(rawValue:)",
    "stringValue", "intValue", "init(stringValue:)", "init(intValue:)", "encode(to:)", "init(from:)",
};
_Static_assert(P_COUNT == CONF_PROTOCOL_COUNT && R_COUNT == CONF_REQUIREMENT_COUNT, "the counts in conf_synth.h");

/* The requirements that the members of each protocol meet. */
static const uint32_t k_needs[P_COUNT] = {
    BIT(R_EQ), BIT(R_HASH_INTO) | BIT(R_HASH_VALUE), BIT(R_LESS), BIT(R_ALL_CASES),
    BIT(R_RAW_TYPE) | BIT(R_RAW_VALUE) | BIT(R_RAW_INIT),
    BIT(R_KEY_STRING) | BIT(R_KEY_INT) | BIT(R_KEY_STRING_INIT) | BIT(R_KEY_INT_INIT), BIT(R_ENCODE), BIT(R_DECODE),
};

/* ---- The index ---- */

typedef struct Type Type;

/* A place that names are declared in: a type, an extension, a function, an accessor or a closure. NULL: the module. */
typedef struct Scope {
    struct Scope *up;
    struct Scope *clause;       /* same generic parameters, without the members of this type */
    AstDecl *decl;              /* NULL for accessors and closures */
    Type *type;                 /* of a type, and of an extension once it is known */
    uint32_t file;
    bool in_if, heritage;
    /* Of an extension that is known: the type as the extension writes it, after aliases, and where that is written. */
    const AstType *extended;
    struct Scope *extended_at;
    uint32_t extended_file;
} Scope;

typedef struct Stated {
    Scope *where;               /* NULL: nowhere */
    const AstAttr *actor;       /* `@MainActor Hashable`: the conformance belongs to this global actor */
    bool implied;
} Stated;

struct Type {
    AstDecl *decl;
    Scope *own;
    DsVec extensions;           /* Scope */
    bool unclear;               /* an extension of it may be in a `#if`, or some extension may or may not be of it */
    bool scanned;
    bool shape_in_if;           /* a `#if` decides about cases or stored properties */
    bool has_macro;             /* a member is a macro that is not expanded */
    uint32_t mark;              /* see leads_to */
    uint32_t written;           /* requirements that are met by hand */
    uint32_t hidden;            /* of these, those whose member not every place in the module sees */
    uint32_t maybe;             /* ... or perhaps */
    const Scope *only_in[R_COUNT]; /* met in an extension with conditions */
    int bits_state;             /* protocols: 0 not looked at, 1 in progress, 2 done */
    uint32_t bits, unknown_bits;
    int defaults_state;
    uint32_t defaults, maybe_defaults;
    bool stated_done;
    Stated stated[P_COUNT];
    uint32_t stated_unknown;    /* protocols that something here might imply */
    const AstType *unknown_item;
    bool exotic, no_copy;
};

typedef struct Entry {
    const void *in;             /* Type, Scope of a function, NULL for the module, or a key in Index */
    StrView name;
    AstDecl *decl;              /* a type or a type alias */
    Type *type;                 /* NULL for an alias */
    Scope *scope;               /* where it is declared */
    uint32_t file;
    uint8_t state;              /* of an alias, see visit_alias */
    bool told;
    struct Entry *next;
} Entry;
enum { ALIAS_NEW, ALIAS_OPEN, ALIAS_SETTLED };

typedef struct Index {
    Arena *arena;
    SourceFile *const *files;
    uint32_t file_count;
    ConfFacts facts;
    const ConfOutside *outside; /* answers about what is not in the files, or NULL */
    const DsFacts *ds;
    DsCtx *c;                   /* for node builders; made from `scratch` in the facts */
    DsCtx scratch;
    DsVec types;                /* Type, in source order */
    DsVec extensions;           /* Scope */
    DsVec operators;            /* Scope whose decl is a function `==` or `<` */
    DsVec open;                 /* OpenOperator */
    uint32_t mark;
    DsVec aliases;              /* Entry, in source order */
    DsVec loose;                /* Entry, declared in extensions that are not bound yet */
    Entry **buckets;
    uint32_t entry_count, bucket_count;
    const void **keys;          /* open addressing: node -> Scope */
    Scope **values;
    uint32_t key_count, key_cap;
    uint32_t file, if_depth;
    /* The addresses of these are containers: names declared in protocols and classes, which other types may inherit, and
     * all types of the module. */
    char inherited_key, any_key;
    const struct Behind *behind;        /* the compositions behind aliases that are being looked at */
} Index;

/* `typealias A = A & P` leads back to itself. */
typedef struct Behind { const AstType *type; const struct Behind *up; } Behind;

static bool is_circle(const Index *x, const AstType *composition) {
    for (const Behind *b = x->behind; b; b = b->up) {
        if (b->type == composition) return true;
    }
    return false;
}

/* Mapping from an operand's generic parameter of a top-level generic operator to a generic parameter of `only_type`
 * (or one of its enclosing generic types). */
typedef struct OpenArgMap {
    const AstType *op_param;
    const Type *owner;
    const AstType *type_param;
} OpenArgMap;

/* A top-level generic operator that might compare values of several types. */
typedef struct OpenOperator {
    Scope *op;
    const AstType *param[2];    /* own generic parameter for each operand, or NULL */
    const Type *only_type;      /* if one operand is a module type, only that type can match */
    const OpenArgMap *arg_maps; /* non-NULL for `func == <T>(lhs: Box<T>, rhs: Box<T>)` style operators */
    uint32_t arg_map_count;
    uint32_t requirement;
    bool has_unknown;
    bool ret_is_param;          /* return type is a generic parameter other than param[0]/param[1] */
} OpenOperator;

static uint32_t mix(const void *p) {
    uint64_t v = (uint64_t)(uintptr_t)p >> 3;
    v *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(v >> 32);
}

static Scope *scope_of(const Index *x, const void *key) {
    if (!key || x->key_cap == 0) return NULL;
    for (uint32_t i = mix(key) & (x->key_cap - 1);; i = (i + 1) & (x->key_cap - 1)) {
        if (!x->keys[i]) return NULL;
        if (x->keys[i] == key) return x->values[i];
    }
}

static void put_scope(Index *x, const void *key, Scope *s) {
    if ((x->key_count + 1) * 2 > x->key_cap) {
        const void **old_keys = x->keys;
        Scope **old_values = x->values;
        uint32_t old = x->key_cap;
        x->key_cap = old ? old * 2 : 256;
        x->keys = ARENA_ALLOC_N(x->arena, const void *, x->key_cap);
        x->values = ARENA_ALLOC_N(x->arena, Scope *, x->key_cap);
        x->key_count = 0;
        for (uint32_t i = 0; i < old; i++) {
            if (old_keys[i]) put_scope(x, old_keys[i], old_values[i]);
        }
    }
    uint32_t i = mix(key) & (x->key_cap - 1);
    while (x->keys[i]) i = (i + 1) & (x->key_cap - 1);
    x->keys[i] = key;
    x->values[i] = s;
    x->key_count++;
}

static uint32_t entry_slot(const Index *x, const void *in, StrView name) {
    return (sv_hash(name) ^ mix(in)) & (x->bucket_count - 1);
}

static void add_entry(Index *x, const void *in, Entry *e) {
    if (x->entry_count >= x->bucket_count) {
        Entry **old = x->buckets;
        uint32_t count = x->bucket_count;
        x->bucket_count = count ? count * 2 : 256;
        x->buckets = ARENA_ALLOC_N(x->arena, Entry *, x->bucket_count);
        for (uint32_t i = 0; i < count; i++) {
            for (Entry *o = old[i], *next; o; o = next) {
                next = o->next;
                uint32_t slot = entry_slot(x, o->in, o->name);
                o->next = x->buckets[slot];
                x->buckets[slot] = o;
            }
        }
    }
    e->in = in;
    uint32_t slot = entry_slot(x, in, e->name);
    e->next = x->buckets[slot];
    x->buckets[slot] = e;
    x->entry_count++;
}

static Entry *next_entry(Entry *e, const void *in, StrView name) {
    while (e && !(e->in == in && sv_eq(e->name, name))) e = e->next;
    return e;
}

static Entry *first_entry(const Index *x, const void *in, StrView name) {
    if (x->bucket_count == 0) return NULL;
    return next_entry(x->buckets[entry_slot(x, in, name)], in, name);
}

/* What the names declared directly in `s` are filed under. */
static const void *container(const Scope *s) {
    if (!s) return NULL;
    return s->type ? (const void *)s->type : (const void *)s;
}

static bool is_type_decl(const AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT: case DECL_ENUM: case DECL_CLASS: case DECL_ACTOR: case DECL_PROTOCOL: return true;
        default: return false;
    }
}

static const void *scope_key(const DsScope *s) {
    if (s->accessor) return s->accessor;
    if (s->closure) return s->closure;
    return s->decl;
}

static Scope *new_scope(Index *x, Scope *up, AstDecl *decl) {
    Scope *s = ARENA_ALLOC(x->arena, Scope);
    s->up = up;
    s->decl = decl;
    s->file = x->file;
    s->in_if = x->if_depth > 0;
    return s;
}

/* Names in the inheritance clause see the parameters and outer scopes, but neither the members being declared
 * nor those that will be inherited. Keep the original scope for members and for the right hand side of an alias. */
static Scope *clause_of(Index *x, Scope *s) {
    if (!s->clause) {
        s->clause = ARENA_ALLOC(x->arena, Scope);
        *s->clause = (Scope){ .up = s->up, .decl = s->decl, .type = s->type, .file = s->file, .heritage = true };
    }
    return s->clause;
}

/* The scope for a place in the walk. Those of functions and closures are made when something is declared in them. */
static Scope *kept_scope(Index *x, const DsScope *s) {
    if (!s) return NULL;
    Scope *known = scope_of(x, scope_key(s));
    if (known) return known;
    Scope *fresh = new_scope(x, kept_scope(x, s->parent), s->accessor ? NULL : s->decl);
    put_scope(x, scope_key(s), fresh);
    return fresh;
}

/* Names in protocols and classes are also filed as such, see resolve_name. */
static void file_entry(Index *x, const void *in, Entry *e) {
    const Type *owner = e->scope ? e->scope->type : NULL;
    if (owner && (owner->decl->kind == DECL_PROTOCOL || owner->decl->kind == DECL_CLASS)) {
        Entry *also = ARENA_ALLOC(x->arena, Entry);
        *also = *e;
        add_entry(x, &x->inherited_key, also);
    }
    add_entry(x, in, e);
}

static void declare(Index *x, StrView name, AstDecl *decl, Type *type, Scope *in) {
    Entry *e = ARENA_ALLOC(x->arena, Entry);
    e->name = name;
    e->decl = decl;
    e->type = type;
    e->scope = in;
    e->file = x->file;
    if (type) {
        Entry *also = ARENA_ALLOC(x->arena, Entry);
        *also = *e;
        add_entry(x, &x->any_key, also);
    } else {
        ds_push(x->c, &x->aliases, e);
    }
    if (in && in->decl && in->decl->kind == DECL_EXTENSION && !in->type) ds_push(x->c, &x->loose, e);
    else file_entry(x, container(in), e);
}

static DsWalk index_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Index *x = (Index *)ctx;
    AstDecl *d = *slot;
    if (d->kind == DECL_IF_CONFIG) {
        x->if_depth++;
    } else if (is_type_decl(d)) {
        Scope *in = kept_scope(x, scope);
        Type *t = ARENA_ALLOC(x->arena, Type);
        t->decl = d;
        t->own = new_scope(x, in, d);
        t->own->type = t;
        put_scope(x, d, t->own);
        ds_push(x->c, &x->types, t);
        declare(x, d->as.type_decl.name.name, d, t, in);
    } else if (d->kind == DECL_EXTENSION) {
        Scope *own = new_scope(x, NULL, d);
        put_scope(x, d, own);
        ds_push(x->c, &x->extensions, own);
    } else if (d->kind == DECL_TYPEALIAS) {
        declare(x, d->as.alias_decl.name.name, d, NULL, kept_scope(x, scope));
    } else if (d->kind == DECL_FUNC && d->as.func_decl.param_count == 2 &&
               (same_name(d->as.func_decl.name.name, "==") || same_name(d->as.func_decl.name.name, "<"))) {
        Scope *own = new_scope(x, kept_scope(x, scope), d);
        put_scope(x, d, own);
        ds_push(x->c, &x->operators, own);
    }
    return DS_GO;
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == DECL_IF_CONFIG) ((Index *)ctx)->if_depth--;
}

static DsWalk index_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == STMT_IF_CONFIG) ((Index *)ctx)->if_depth++;
    return DS_GO;
}

static void leave_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == STMT_IF_CONFIG) ((Index *)ctx)->if_depth--;
}

/* ---- Names ---- */

typedef enum RefKind {
    REF_UNKNOWN = 0,    /* more than one meaning, or too deep */
    REF_FOREIGN,        /* the declaration resolver supplies its facts */
    REF_TYPE,           /* a type of the module */
    REF_PARAM,          /* a generic parameter, an associated type, or a member of one */
    REF_SHAPE,          /* a tuple, function, array ... */
} RefKind;

typedef struct Ref {
    RefKind kind;
    Type *type;
    const AstType *written;     /* after type aliases; its arguments are those of the type */
    Scope *at;                  /* where `written` is written; NULL: at the top level of `file` */
    uint32_t file;              /* of a REF_TYPE and a REF_FOREIGN */
} Ref;

static StrView bare_attr_name(const AstAttr *a) {
    bool at = a->name.len > 0 && a->name.ptr[0] == '@';
    return at ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name;
}

/* Without parentheses, attributes and specifiers. */
static const AstType *strip(const AstType *t) {
    while (t) {
        if (t->kind == TYPE_ATTRIBUTED) {
            t = t->as.attributed.inner;
        } else if (t->kind == TYPE_TUPLE && t->as.tuple.elem_count == 1 && t->as.tuple.elems[0].label.len == 0) {
            t = t->as.tuple.elems[0].type;
        } else {
            break;
        }
    }
    return t;
}

static bool declares_param(const AstDecl *d, StrView name) {
    if (!d) return false;
    const AstGenericClause *g = NULL;
    if (is_type_decl(d)) {
        g = &d->as.type_decl.generics;
        for (uint32_t i = 0; d->kind == DECL_PROTOCOL && i < d->as.type_decl.member_count; i++) {
            const AstDecl *m = d->as.type_decl.members[i];
            if (m && m->kind == DECL_ASSOCIATEDTYPE && sv_eq(m->as.alias_decl.name.name, name)) return true;
        }
    } else if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        g = &d->as.func_decl.generics;
    }
    for (uint32_t i = 0; g && i < g->param_count; i++) {
        if (sv_eq(g->params[i].name.name, name)) return true;
    }
    return false;
}

static bool is_file_private(const AstDecl *d) {
    return (d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) != 0;
}

/* The only declaration of the name in one place that `file` can see. */
static Entry *only_entry(const Index *x, const void *in, StrView name, uint32_t file, bool *several) {
    Entry *found = NULL;
    for (Entry *e = first_entry(x, in, name); e; e = next_entry(e->next, in, name)) {
        if (is_file_private(e->decl) && e->file != file) continue;
        if (found) *several = true;
        found = e;
    }
    return found;
}

static Ref resolve(Index *x, Scope *at, const AstType *t, int depth);
static ConfAnswer ask_is_class(const Index *x, const Ref *r);
static ConfName ask_name(const Index *x, const Ref *r);

static bool knows_clause(const Index *x, const Scope *at) {
    return at && at->heritage && x->outside && x->outside->knows_place && x->outside->knows_place(x->outside->ctx, at->decl);
}

static Ref foreign(const Index *x, const AstType *t, Scope *at) {
    return (Ref){ .kind = REF_FOREIGN, .written = t, .at = at, .file = at ? at->file : x->file };
}

static Ref follow(Index *x, Entry *e, const AstType *t, Scope *at, int depth) {
    Ref r = { .kind = REF_TYPE, .type = e->type, .written = t, .at = at, .file = at ? at->file : x->file };
    if (e->type) return r;
    if (!e->decl->as.alias_decl.aliased_type) return (Ref){0};
    const uint32_t params = e->decl->as.alias_decl.generics.param_count;
    if (params) {
        /* A generic alias can add or reorder arguments of a superclass. Leave the complete specialization for
         * the declaration resolver, in the scope of its use. The checker validates the arguments as written. */
        if (!depth && params == t->as.named.generic_arg_count && knows_clause(x, at) && at->decl->kind == DECL_CLASS) {
            r = foreign(x, t, at);
            if (ask_is_class(x, &r) == CONF_YES) return r;
        }
        return (Ref){0};
    }
    const uint32_t file = x->file;
    x->file = e->file;
    r = resolve(x, e->scope, e->decl->as.alias_decl.aliased_type, depth + 1);
    x->file = file;
    /* An alias for Any or a relaxed constraint denotes an existential. Have the declaration resolver check the
     * written name as it would an imported alias. Only a directly written suppression disables derivation. */
    if (!depth && r.kind == REF_SHAPE && (r.written->kind == TYPE_ANY || r.written->kind == TYPE_SUPPRESSED) &&
        knows_clause(x, at)) return foreign(x, t, at);
    return r;
}

static ConfAnswer ask_same(const Index *x, const Ref *a, const Ref *b);

static Ref resolve_member(Index *x, Scope *at, const AstType *t, int depth) {
    Ref base = resolve(x, at, t->as.named.base, depth + 1);
    if (base.kind == REF_PARAM) return (Ref){ .kind = REF_PARAM, .written = t, .at = at };
    if (base.kind == REF_FOREIGN) {
        /* An extension of an imported type has no local container in the index,
         * but the types it declares still belong to this module. Match the base
         * by identity in its own file, not by the spelling of its last name. */
        Entry *member = NULL;
        for (uint32_t i = 0; i < x->loose.count; i++) {
            Entry *e = (Entry *)x->loose.items[i];
            if (!sv_eq(e->name, t->as.named.name.name) || (is_file_private(e->decl) && e->file != base.file)) continue;
            Ref owner = { .kind = REF_FOREIGN, .written = e->scope->decl->as.type_decl.ext_type, .file = e->file };
            if (ask_same(x, &base, &owner) != CONF_YES) continue;
            if (member) return (Ref){0};
            member = e;
        }
        return member ? follow(x, member, t, at, depth) : foreign(x, t, at);
    }
    if (base.kind != REF_TYPE) return (Ref){0};
    bool several = false;
    Entry *e = only_entry(x, base.type, t->as.named.name.name, at ? at->file : x->file, &several);
    if (!e || several) return (Ref){0};
    return follow(x, e, t, at, depth);
}

static bool may_inherit_names(const Type *t) {
    if (t->decl->as.type_decl.inherit_count > 0) return true;
    for (uint32_t i = 0; i < t->extensions.count; i++) {
        if (((const Scope *)t->extensions.items[i])->decl->as.type_decl.inherit_count > 0) return true;
    }
    return false;
}

static Ref resolve_name(Index *x, Scope *at, const AstType *t, int depth) {
    StrView name = t->as.named.name.name;
    uint32_t file = at ? at->file : x->file;
    bool inherits = false;
    for (Scope *s = at; s; s = s->up) {
        bool several = false;
        Entry *e = s->heritage ? NULL : only_entry(x, container(s), name, file, &several);
        if (several) return (Ref){0};
        if (e) return follow(x, e, t, at, depth);
        /* In an extension the parameters of the type and of those around it are visible. */
        const Scope *owner = s->decl && s->decl->kind == DECL_EXTENSION && s->type ? s->type->own : s;
        for (const Scope *o = owner; o; o = owner == s ? NULL : o->up) {
            /* Associated types, including primary ones, are members of the protocol. */
            if (o->heritage && o->decl->kind == DECL_PROTOCOL) continue;
            if (declares_param(o->decl, name)) return (Ref){ .kind = REF_PARAM, .written = t, .at = at };
        }
        inherits |= !s->heritage && s->type && may_inherit_names(s->type);
    }
    /* A protocol or superclass of the module may declare a type of this name for those that inherit from it. */
    if (inherits && first_entry(x, &x->inherited_key, name)) {
        /* Only the declaration resolver can say whether the enclosing type inherited this particular name. */
        bool under_known = knows_clause(x, at);
        if (!under_known && at && at->heritage && x->outside && x->outside->knows_place) {
            for (const Scope *s = at->up; s; s = s->up) {
                if (s->decl && x->outside->knows_place(x->outside->ctx, s->decl)) { under_known = true; break; }
                if (!s->heritage && s->type && may_inherit_names(s->type)) break;
            }
        }
        if (!depth && under_known) {
            const Ref r = foreign(x, t, at);
            if (ask_name(x, &r).is_protocol == CONF_YES) return r;
        }
        return (Ref){0};
    }
    bool several = false;
    Entry *e = only_entry(x, NULL, name, file, &several);
    if (several) return (Ref){0};
    if (e) return follow(x, e, t, at, depth);
    return foreign(x, t, at);
}

static Ref resolve(Index *x, Scope *at, const AstType *t, int depth) {
    t = strip(t);
    if (!t || depth > MAX_DEPTH) return (Ref){0};
    if (t->kind == TYPE_SELF) {
        for (Scope *s = at; s; s = s->up) {
            if (s->type) return (Ref){ .kind = REF_TYPE, .type = s->type, .written = NULL, .at = at };
        }
        return (Ref){0};
    }
    if (t->kind != TYPE_NAMED) return (Ref){ .kind = REF_SHAPE, .written = t, .at = at };
    return t->as.named.base ? resolve_member(x, at, t, depth) : resolve_name(x, at, t, depth);
}

/* ---- Extensions and operators find their types ---- */

static uint32_t path_length(const AstType *t) {
    uint32_t n = 0;
    for (; t && t->kind == TYPE_NAMED; t = t->as.named.base) n++;
    return n;
}

static bool bind_extension(Index *x, Scope *ext) {
    x->file = ext->file;
    Ref r = resolve(x, NULL, ext->decl->as.type_decl.ext_type, 0);
    if (r.kind != REF_TYPE) return false;
    ext->type = r.type;
    ext->extended = r.written;
    ext->extended_at = r.at;
    ext->extended_file = r.file;
    ds_push(x->c, &r.type->extensions, ext);
    return true;
}

/* The names in extensions are filed under the type as soon as it is known. */
static void file_loose(Index *x) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < x->loose.count; i++) {
        Entry *e = (Entry *)x->loose.items[i];
        if (e->scope->type) file_entry(x, e->scope->type, e);
        else x->loose.items[kept++] = e;
    }
    x->loose.count = kept;
}

/* An extension of a type that the files do not name for certain. */
static void doubt_extension(Index *x, const Scope *ext) {
    const AstType *t = strip(ext->decl->as.type_decl.ext_type);
    if (!t || t->kind != TYPE_NAMED) return;
    x->file = ext->file;
    Ref r = resolve(x, NULL, t, 0);
    if (r.kind == REF_FOREIGN) return;
    StrView name = t->as.named.name.name;
    for (Entry *e = first_entry(x, &x->any_key, name); e; e = next_entry(e->next, &x->any_key, name)) {
        e->type->unclear = true;
    }
}

static void bind_extensions(Index *x) {
    /* `extension A.B` needs what the extensions of `A` declare, so short names go first. */
    uint32_t longest = 1;
    for (uint32_t i = 0; i < x->extensions.count; i++) {
        uint32_t n = path_length(((Scope *)x->extensions.items[i])->decl->as.type_decl.ext_type);
        if (n > longest) longest = n;
    }
    if (longest > MAX_DEPTH) longest = MAX_DEPTH;
    for (uint32_t round = 1; round <= longest + 1; round++) {
        for (uint32_t i = 0; i < x->extensions.count; i++) {
            Scope *ext = (Scope *)x->extensions.items[i];
            uint32_t n = path_length(ext->decl->as.type_decl.ext_type);
            if (!ext->type && (n == round || round == longest + 1)) bind_extension(x, ext);
        }
        file_loose(x);
    }
    for (uint32_t i = 0; i < x->extensions.count; i++) {
        Scope *ext = (Scope *)x->extensions.items[i];
        if (!ext->type) doubt_extension(x, ext);
        else if (ext->in_if && ext->decl->as.type_decl.inherit_count > 0) ext->type->unclear = true;
    }
}

/* `extension G<Int>`, also through an alias of `G<Int>` */
static bool gives_arguments(const Scope *ext) {
    const AstType *t = ext->extended ? ext->extended : strip(ext->decl->as.type_decl.ext_type);
    return t && t->kind == TYPE_NAMED && t->as.named.generic_arg_count > 0;
}

static bool has_conditions(const Scope *s) {
    const AstDecl *d = s->decl;
    if (!d || d->kind != DECL_EXTENSION) return false;
    return d->as.type_decl.where_clause.req_count > 0 || gives_arguments(s);
}

static void meet(Type *t, uint32_t requirement, const Scope *in, bool doubtful) {
    if (doubtful) {
        t->maybe |= BIT(requirement);
    } else if (in && has_conditions(in)) {
        if (t->only_in[requirement]) t->maybe |= BIT(requirement);
        else t->only_in[requirement] = in;
    } else {
        t->written |= BIT(requirement);
    }
}

/* `Box<T>` in Box: the arguments are the parameters of the type itself. */
static bool is_the_type_itself(const Type *t, const AstType *written) {
    const AstGenericClause *g = &t->decl->as.type_decl.generics;
    if (!written || written->kind != TYPE_NAMED || written->as.named.generic_arg_count == 0) return true;
    if (written->as.named.generic_arg_count != g->param_count) return false;
    for (uint32_t i = 0; i < g->param_count; i++) {
        const AstType *arg = strip(written->as.named.generic_args[i]);
        if (!arg || arg->kind != TYPE_NAMED || arg->as.named.base || arg->as.named.generic_arg_count > 0) return false;
        if (g->params[i].is_pack || !sv_eq(arg->as.named.name.name, g->params[i].name.name)) return false;
    }
    return true;
}

static bool is_plain_name(const AstType *t) {
    return !t || t->kind != TYPE_NAMED || t->as.named.generic_arg_count == 0;
}

/* The parameter of `func` itself that `t` names directly (no `.Member`, no generic arguments). */
static const AstType *own_param_one(const AstDecl *func, const AstType *t) {
    t = strip(t);
    if (!t || t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count > 0) return NULL;
    const AstGenericClause *g = &func->as.func_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (sv_eq(g->params[i].name.name, t->as.named.name.name)) return t;
    }
    return NULL;
}

static bool has_autoclosure(const AstType *t) {
    for (; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner) {
        for (uint32_t i = 0; i < t->as.attributed.attrs.count; i++) {
            if (same_name(bare_attr_name(&t->as.attributed.attrs.items[i]), "autoclosure")) return true;
        }
    }
    return false;
}

static bool is_unavailable_op(const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        if (!same_name(bare_attr_name(a), "available")) continue;
        if (a->raw_args.len && strstr(a->raw_args.ptr, "unavailable")) {
            /* Rough guard only when `*` is present: `@available(*, unavailable)`. */
            const char *p = memchr(a->raw_args.ptr, '*', a->raw_args.len);
            if (p) return true;
        }
    }
    return false;
}

static bool in_local_scope(const Scope *s) {
    for (; s; s = s->up) {
        if (!s->decl) return true;
        if (!is_type_decl(s->decl) && s->decl->kind != DECL_EXTENSION) return true;
    }
    return false;
}

static bool record_arg_map(Index *x, DsVec *maps, const AstType *op_param, const Type *owner,
                           const AstType *type_param) {
    StrView oname = op_param->as.named.name.name;
    StrView tname = type_param->as.named.name.name;
    for (uint32_t i = 0; i < maps->count; i++) {
        const OpenArgMap *m = (const OpenArgMap *)maps->items[i];
        if (sv_eq(m->op_param->as.named.name.name, oname)) {
            return m->owner == owner && sv_eq(m->type_param->as.named.name.name, tname);
        }
    }
    OpenArgMap *m = ARENA_ALLOC(x->arena, OpenArgMap);
    *m = (OpenArgMap){ .op_param = op_param, .owner = owner, .type_param = type_param };
    ds_push(x->c, maps, m);
    return true;
}

/* Map a written instantiation like `Box<T>` or `Outer<T>.Inner` of `t` onto `func`'s own generic parameters. */
static bool map_generic_operand(Index *x, const AstDecl *func, const Type *t, const AstType *written, bool member, DsVec *maps) {
    const Scope *s = t->own;
    for (const AstType *w = strip(written); w; w = strip(w->as.named.base)) {
        if (w->kind != TYPE_NAMED) return false;
        while (s && !s->type) s = s->up;
        if (!s || !s->type) return false;
        const Type *cur = s->type;
        const AstGenericClause *g = &cur->decl->as.type_decl.generics;
        if (g->param_count == 0) {
            if (w->as.named.generic_arg_count > 0) return false;
        } else {
            if (w->as.named.generic_arg_count != g->param_count) return false;
            for (uint32_t i = 0; i < g->param_count; i++) {
                const AstType *arg = strip(w->as.named.generic_args[i]);
                const AstType *op_p = own_param_one(func, arg);
                if (!op_p && member && arg && arg->kind == TYPE_NAMED && !arg->as.named.base &&
                    !arg->as.named.generic_arg_count && sv_eq(arg->as.named.name.name, g->params[i].name.name)) continue;
                if (!op_p) return false;
                AstType *tp = ds_named_type(x->c, g->params[i].name.name, NULL, 0, g->params[i].name.loc);
                if (!record_arg_map(x, maps, op_p, cur, tp)) return false;
            }
        }
        s = (s->decl && s->decl->kind == DECL_EXTENSION && s->type) ? s->type->own->up : s->up;
    }
    return true;
}

static bool all_func_params_mapped(const AstDecl *func, const DsVec *maps) {
    const AstGenericClause *g = &func->as.func_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) {
        bool found = false;
        for (uint32_t k = 0; k < maps->count; k++) {
            const OpenArgMap *m = (const OpenArgMap *)maps->items[k];
            if (sv_eq(m->op_param->as.named.name.name, g->params[i].name.name)) { found = true; break; }
        }
        if (!found) return false;
    }
    return true;
}

static ConfAnswer param_satisfies_type(Index *x, const Scope *where, Scope *constraint_scope,
                                       const AstType *param, const AstType *constraint);

static bool same_as_target(Index *x, const Scope *op, const Ref *r, const AstType *raw, Type *target) {
    if (r->kind == REF_TYPE) return r->type == target;
    if ((r->kind != REF_UNKNOWN && r->kind != REF_FOREIGN) || !x->outside || !x->outside->same_type) return false;
    const Scope *owner = op->up;
    if (!owner || owner->type != target) return false;
    const AstType *param = strip(raw);
    if (!param) return false;
    Ref lhs = foreign(x, param, (Scope *)(uintptr_t)op);
    Ref rhs;
    if (owner->decl && owner->decl->kind == DECL_EXTENSION && owner->extended) {
        rhs = (Ref){ .kind = REF_FOREIGN, .written = owner->extended, .at = owner->extended_at, .file = owner->extended_file };
    } else if (target->decl->kind != DECL_CLASS) {
        AstType *self_t = ARENA_ALLOC(x->arena, AstType);
        *self_t = (AstType){ .kind = TYPE_SELF, .loc = owner->decl ? owner->decl->loc : param->loc };
        rhs = (Ref){ .kind = REF_FOREIGN, .written = self_t, .at = (Scope *)(uintptr_t)owner, .file = owner->file };
    } else {
        return false;
    }
    return ask_same(x, &lhs, &rhs) == CONF_YES;
}

static ConfPlace place_of(const Index *x, const Ref *r, const Scope *holds);

/* `static func == (a: S, b: S)` in any place compares values of S. */
static void bind_operator(Index *x, Scope *op) {
    const AstDecl *d = op->decl;
    if (d->mods & (MOD_PREFIX | MOD_POSTFIX | MOD_ASYNC | MOD_THROWS | MOD_RETHROWS)) return;
    if (d->as.func_decl.throws_type || is_unavailable_op(d)) return;
    const bool local = in_local_scope(op->up);
    if (local && (!op->up || !op->up->type)) return;
    if (op->up && op->up->decl && op->up->decl->kind == DECL_PROTOCOL) return;
    if (op->up && !(d->mods & (MOD_STATIC | MOD_CLASS))) return;
    const AstParam *params = d->as.func_decl.params;
    for (uint32_t i = 0; i < 2; i++) {
        if (params[i].is_variadic || ast_has_specifier(params[i].type, "inout") || has_autoclosure(params[i].type)) return;
    }
    if (!d->as.func_decl.ret_type) return;
    uint32_t requirement = same_name(d->as.func_decl.name.name, "==") ? R_EQ : R_LESS;
    x->file = op->file;
    Ref ret = resolve(x, op, d->as.func_decl.ret_type, 0);
    if (ret.kind == REF_SHAPE || ret.kind == REF_TYPE) return;
    if (ret.kind == REF_FOREIGN && x->outside && x->outside->is_bool) {
        const ConfPlace at = place_of(x, &ret, NULL);
        if (x->outside->is_bool(x->outside->ctx, &at, ret.written) == CONF_NO) return;
    }
    Ref a = resolve(x, op, params[0].type, 0), b = resolve(x, op, params[1].type, 0);
    /* Member operators can only witness their own type (or conforming types via protocol_defaults / library_supplies),
     * never arbitrary unrelated types via x->open. */
    if (op->up) {
        Type *target = (a.kind == REF_TYPE && b.kind == REF_TYPE) ? a.type : op->up->type;
        if (!target) return;
        if (local && target != op->up->type) return;
        if (a.kind == REF_TYPE && b.kind == REF_TYPE) {
            if (a.type != b.type) return;
        } else if (!same_as_target(x, op, &a, params[0].type, target) ||
                   !same_as_target(x, op, &b, params[1].type, target)) {
            return;
        }
        const bool inside = op->up->type == target;
        const AstType *written[2] = { a.written ? a.written : strip(params[0].type),
                                      b.written ? b.written : strip(params[1].type) };
        bool args = d->as.func_decl.generics.param_count > 0 || d->as.func_decl.where_clause.req_count > 0;
        for (uint32_t i = 0; i < 2; i++) args |= !inside ? !is_plain_name(written[i]) : !is_the_type_itself(target, written[i]);
        /* Each operator parameter must have one substitution for two Self
         * operands. Distinct parameters may take the same substitution. */
        if (inside && d->as.func_decl.generics.param_count > 0) {
            DsVec maps = {0};
            bool covers = map_generic_operand(x, d, target, written[0], true, &maps) &&
                          map_generic_operand(x, d, target, written[1], true, &maps) &&
                          maps.count > 0 && all_func_params_mapped(d, &maps);
            for (const Scope *s = target->own->up; covers && s; s = s->up) {
                if (!s->type) continue;
                const AstGenericClause *eg = &s->type->decl->as.type_decl.generics;
                for (uint32_t i = 0; covers && i < eg->param_count; i++) {
                    for (uint32_t k = 0; k < d->as.func_decl.generics.param_count; k++) {
                        if (sv_eq(eg->params[i].name.name, d->as.func_decl.generics.params[k].name.name)) {
                            covers = false;
                            break;
                        }
                    }
                }
            }
            for (uint32_t k = 0; covers && k < d->as.func_decl.generics.param_count; k++) {
                const AstGenericParam *gp = &d->as.func_decl.generics.params[k];
                if (!gp->constraint) continue;
                const OpenArgMap *found = NULL;
                for (uint32_t i = 0; i < maps.count; i++) {
                    const OpenArgMap *m = (const OpenArgMap *)maps.items[i];
                    if (sv_eq(m->op_param->as.named.name.name, gp->name.name)) { found = m; break; }
                }
                if (!found || param_satisfies_type(x, op->up, op, found->type_param, gp->constraint) != CONF_YES) {
                    covers = false;
                }
            }
            for (uint32_t k = 0; covers && k < d->as.func_decl.where_clause.req_count; k++) {
                const AstGenericReq *req = &d->as.func_decl.where_clause.reqs[k];
                const AstType *lhs = strip(req->lhs);
                if (req->kind != REQ_CONFORM || !lhs || lhs->kind != TYPE_NAMED || lhs->as.named.base ||
                    lhs->as.named.generic_arg_count > 0) {
                    covers = false;
                    break;
                }
                const OpenArgMap *found = NULL;
                for (uint32_t i = 0; i < maps.count; i++) {
                    const OpenArgMap *m = (const OpenArgMap *)maps.items[i];
                    if (sv_eq(m->op_param->as.named.name.name, lhs->as.named.name.name)) { found = m; break; }
                }
                if (!found || param_satisfies_type(x, op->up, op, found->type_param, req->rhs) != CONF_YES) {
                    covers = false;
                }
            }
            if (covers) args = false;
        }
        meet(target, requirement, inside ? op->up : NULL, op->in_if || args);
        return;
    }
    if (a.kind == REF_SHAPE || b.kind == REF_SHAPE || a.kind == REF_FOREIGN || b.kind == REF_FOREIGN) return;
    if (a.kind == REF_TYPE && b.kind == REF_TYPE) {
        if (a.type != b.type) return;
        bool generic_op = d->as.func_decl.generics.param_count > 0 || d->as.func_decl.where_clause.req_count > 0;
        bool args = generic_op;
        const AstType *written[2] = { a.written, b.written };
        for (uint32_t i = 0; i < 2; i++) args |= !is_plain_name(written[i]);
        if (generic_op && d->as.func_decl.generics.param_count > 0) {
            DsVec maps = {0};
            if (map_generic_operand(x, d, a.type, written[0], false, &maps) &&
                map_generic_operand(x, d, b.type, written[1], false, &maps) &&
                maps.count > 0 && all_func_params_mapped(d, &maps)) {
                OpenArgMap *flat = ARENA_ALLOC_N(x->arena, OpenArgMap, maps.count);
                for (uint32_t i = 0; i < maps.count; i++) flat[i] = *(const OpenArgMap *)maps.items[i];
                OpenOperator *open = ARENA_ALLOC(x->arena, OpenOperator);
                *open = (OpenOperator){
                    .op = op, .only_type = a.type, .arg_maps = flat, .arg_map_count = maps.count,
                    .requirement = requirement, .ret_is_param = ret.kind == REF_PARAM,
                };
                ds_push(x->c, &x->open, open);
                return;
            }
        }
        meet(a.type, requirement, NULL, op->in_if || args);
        return;
    }
    const AstType *p0 = a.kind == REF_PARAM ? own_param_one(d, params[0].type) : NULL;
    const AstType *p1 = b.kind == REF_PARAM ? own_param_one(d, params[1].type) : NULL;
    const Type *only = a.kind == REF_TYPE ? a.type : b.kind == REF_TYPE ? b.type : NULL;
    const bool has_unknown = a.kind == REF_UNKNOWN || b.kind == REF_UNKNOWN || ret.kind == REF_UNKNOWN;
    /* Swift's isMemberOperator requires at least one parameter to be the conforming nominal or a direct generic param. */
    if (!has_unknown && !only && !p0 && !p1) return;
    /* `func == <T>(a: T, b: T) -> T` can never return Swift.Bool for a module-declared struct/enum. */
    if (ret.kind == REF_PARAM) {
        const AstType *rp = own_param_one(d, d->as.func_decl.ret_type);
        if (rp && ((p0 && sv_eq(rp->as.named.name.name, p0->as.named.name.name)) ||
                   (p1 && sv_eq(rp->as.named.name.name, p1->as.named.name.name)))) return;
    }
    OpenOperator *open = ARENA_ALLOC(x->arena, OpenOperator);
    *open = (OpenOperator){
        .op = op, .param = { p0, p1 }, .only_type = only, .requirement = requirement,
        .has_unknown = has_unknown || (a.kind == REF_PARAM && !p0) || (b.kind == REF_PARAM && !p1),
        .ret_is_param = ret.kind == REF_PARAM,
    };
    ds_push(x->c, &x->open, open);
}

static void index_files(Index *x) {
    DsVisitor v = { .ctx = x, .decl = index_decl, .stmt = index_stmt, .leave_decl = leave_decl, .leave_stmt = leave_stmt };
    for (uint32_t i = 0; i < x->file_count; i++) {
        x->file = i;
        x->if_depth = 0;
        ds_walk_file(&v, x->files[i]);
    }
    /* Extensions know their file, but no scope around them. */
    bind_extensions(x);
    for (uint32_t i = 0; i < x->operators.count; i++) bind_operator(x, (Scope *)x->operators.items[i]);
}

/* ---- What a type has by hand ---- */

static StrView only_label(const AstDecl *d) {
    if (d->as.func_decl.param_count != 1) return sv_empty();
    const AstParam *p = &d->as.func_decl.params[0];
    return p->label.len > 0 ? p->label : p->name.name;
}

static bool is_static(const AstDecl *d) {
    return (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
}

static int met_by_value(const AstDecl *d, StrView name) {
    if (is_static(d)) return same_name(name, "allCases") ? R_ALL_CASES : -1;
    if (same_name(name, "hashValue")) return R_HASH_VALUE;
    if (same_name(name, "rawValue")) return R_RAW_VALUE;
    if (same_name(name, "stringValue")) return R_KEY_STRING;
    if (same_name(name, "intValue")) return R_KEY_INT;
    return -1;
}

static int met_by_func(const AstDecl *d) {
    StrView label = only_label(d);
    if (d->kind == DECL_INIT) {
        if (same_name(label, "rawValue")) return R_RAW_INIT;
        if (same_name(label, "stringValue")) return R_KEY_STRING_INIT;
        if (same_name(label, "intValue")) return R_KEY_INT_INIT;
        return same_name(label, "from") ? R_DECODE : -1;
    }
    if (is_static(d)) return -1;
    if (same_name(d->as.func_decl.name.name, "hash") && same_name(label, "into")) return R_HASH_INTO;
    return same_name(d->as.func_decl.name.name, "encode") && same_name(label, "to") ? R_ENCODE : -1;
}

static bool find_raw_type(Index *x, const Type *t, Ref *out);

/* Explicit `typealias RawValue = ...` declared on the enum or an unconditional extension. */
static bool find_raw_value_alias(Index *x, const Type *t, Ref *out) {
    if (!t || !t->decl || t->decl->kind != DECL_ENUM) return false;
    const AstDecl *alias = NULL;
    Scope *scope = t->own;
    for (uint32_t i = 0; !alias && i < t->decl->as.type_decl.member_count; i++) {
        const AstDecl *m = t->decl->as.type_decl.members[i];
        if (m && m->kind == DECL_TYPEALIAS && same_name(m->as.alias_decl.name.name, "RawValue")) alias = m;
    }
    for (uint32_t i = 0; !alias && i < t->extensions.count; i++) {
        Scope *ext = (Scope *)t->extensions.items[i];
        if (ext->in_if || has_conditions(ext)) continue;
        for (uint32_t k = 0; !alias && k < ext->decl->as.type_decl.member_count; k++) {
            const AstDecl *m = ext->decl->as.type_decl.members[k];
            if (m && m->kind == DECL_TYPEALIAS && same_name(m->as.alias_decl.name.name, "RawValue")) {
                alias = m;
                scope = ext;
            }
        }
    }
    if (!alias || !alias->as.alias_decl.aliased_type) return false;
    const uint32_t saved = x->file;
    x->file = scope ? scope->file : t->own->file;
    *out = resolve(x, scope, alias->as.alias_decl.aliased_type, 0);
    x->file = saved;
    return out->kind != REF_UNKNOWN;
}

/* The only parameter of a member with the right name and label. Only a type that is certainly another one says no:
 * `init(from: [Int])` leaves `init(from: any Decoder)` to be derived. */
static bool takes_the_type(Index *x, Type *t, const Scope *in, const AstDecl *d, uint32_t requirement) {
    static const char *const k_types[R_COUNT] = {
        [R_HASH_INTO] = "Hasher", [R_KEY_STRING_INIT] = "String", [R_KEY_INT_INIT] = "Int", [R_ENCODE] = "Encoder",
        [R_DECODE] = "Decoder",
    };
    const AstType *given = strip(d->as.func_decl.params[0].type);
    if (given && given->kind == TYPE_EXISTENTIAL) given = strip(given->as.unary.inner);
    if (!given || d->as.func_decl.params[0].is_variadic) return given == NULL;
    if (given->kind == TYPE_COMPOSITION || given->kind == TYPE_OPAQUE) return true;
    if (given->kind == TYPE_NAMED && !given->as.named.base) {
        const AstGenericClause *g = &d->as.func_decl.generics;
        for (uint32_t i = 0; i < g->param_count; i++) {
            if (sv_eq(g->params[i].name.name, given->as.named.name.name)) return true;
        }
    }
    x->file = in ? in->file : t->own->file;
    Ref has = resolve(x, in ? (Scope *)(uintptr_t)in : t->own, given, 0), wants;
    if (requirement == R_RAW_INIT) {
        if (!find_raw_value_alias(x, t, &wants) && !find_raw_type(x, t, &wants)) return true;
    } else {
        AstType *name = ds_named_type(x->c, sv_from_cstr(k_types[requirement]), NULL, 0, d->loc);
        AstType swift_probe = { .kind = TYPE_NAMED };
        swift_probe.as.named.name.name = sv_from_cstr("Swift");
        if (resolve(x, NULL, &swift_probe, 0).kind == REF_FOREIGN) {
            name->as.named.base = ds_named_type(x->c, sv_from_cstr("Swift"), NULL, 0, d->loc);
        }
        wants = (Ref){ .kind = REF_FOREIGN, .written = name, .file = x->file };
    }
    if (has.kind == REF_SHAPE && has.written->kind != TYPE_COMPOSITION && has.written->kind != TYPE_EXISTENTIAL) {
        return wants.kind == REF_SHAPE;
    }
    if (has.kind == REF_TYPE) return wants.kind == REF_TYPE ? has.type == wants.type : wants.kind == REF_UNKNOWN;
    if (has.kind != REF_FOREIGN) return true;
    return wants.kind != REF_FOREIGN ? wants.kind != REF_TYPE : ask_same(x, &has, &wants) != CONF_NO;
}

static bool is_observer(StrView kind) {
    return same_name(kind, "willSet") || same_name(kind, "didSet");
}

static bool is_stored(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        if (!is_observer(b->accessors[i].kind)) return false;
    }
    return b->accessor_count > 0 || !b->has_accessor_block;
}

static const AstPattern *plain_pattern(const AstPattern *p) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    return p;
}

static void scan_members(Index *x, Type *t, AstDecl *const *members, uint32_t count, const Scope *in, bool in_if);

static void scan_member(Index *x, Type *t, const AstDecl *d, const Scope *in, bool in_if) {
    int met = -1;
    switch (d->kind) {
        case DECL_IF_CONFIG:
            for (uint32_t i = 0; i < d->as.if_config.clause_count; i++) {
                scan_members(x, t, d->as.if_config.clauses[i].decls, d->as.if_config.clauses[i].decl_count, in, true);
            }
            return;
        case DECL_ENUM_CASE: t->shape_in_if |= in_if; return;
        case DECL_POUND_EXPR: {
            const AstExpr *e = d->as.pound_decl.expr;
            bool message = e && e->kind == EXPR_POUND_EXPR &&
                           (same_name(e->as.pound.name, "warning") || same_name(e->as.pound.name, "#warning"));
            t->has_macro |= !message;
            return;
        }
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                const AstPattern *p = plain_pattern(b->pattern);
                if (in_if && !is_static(d) && is_stored(b)) t->shape_in_if = true;
                int value = p && p->kind == PAT_IDENT ? met_by_value(d, p->as.ident.name) : -1;
                if (value >= 0) meet(t, (uint32_t)value, in, in_if);
            }
            return;
        case DECL_FUNC: case DECL_INIT:
            met = met_by_func(d);
            if (met >= 0 && !takes_the_type(x, t, in, d, (uint32_t)met)) met = -1;
            break;
        case DECL_TYPEALIAS:
            if (same_name(d->as.alias_decl.name.name, "AllCases")) met = R_ALL_CASES_TYPE;
            if (same_name(d->as.alias_decl.name.name, "RawValue")) met = R_RAW_TYPE;
            break;
        default: return;
    }
    if (met < 0) return;
    meet(t, (uint32_t)met, in, in_if);
    if (is_file_private(d)) t->hidden |= BIT(met);
}

static void scan_members(Index *x, Type *t, AstDecl *const *members, uint32_t count, const Scope *in, bool in_if) {
    for (uint32_t i = 0; i < count; i++) {
        if (members[i]) scan_member(x, t, members[i], in, in_if);
    }
}

/* For a protocol only its extensions count: what it declares itself are requirements. */
static void scan(Index *x, Type *t) {
    if (t->scanned) return;
    t->scanned = true;
    const AstDecl *d = t->decl;
    if (d->kind != DECL_PROTOCOL) scan_members(x, t, d->as.type_decl.members, d->as.type_decl.member_count, NULL, false);
    for (uint32_t i = 0; i < t->extensions.count; i++) {
        const Scope *ext = (const Scope *)t->extensions.items[i];
        scan_members(x, t, ext->decl->as.type_decl.members, ext->decl->as.type_decl.member_count, ext, ext->in_if);
    }
}

/* ---- Attributes ---- */

/* Is it known to be no macro, wrapper or builder? */
static bool is_plain_attr(const DsCtx *c, const AstAttr *a) {
    return c->facts->plain_attr && c->facts->plain_attr(c->facts->ctx, a);
}

bool conf_is_global_actor(const DsCtx *c, const AstAttr *a) {
    return c->facts->global_actor && c->facts->global_actor(c->facts->ctx, a);
}

/* ---- What a protocol implies ---- */

static const AstDecl *decl_at(const Scope *s) {
    return s ? s->decl : NULL;
}

/* The innermost place around `s` that can be asked about. What the files do not declare means the same in all of them. */
static const AstDecl *known_place(const Index *x, const Scope *s) {
    while (s && !(s->decl && x->outside->knows_place && x->outside->knows_place(x->outside->ctx, s->decl))) s = s->up;
    return decl_at(s);
}

static ConfPlace place_of(const Index *x, const Ref *r, const Scope *holds) {
    const AstDecl *where = known_place(x, r->at);
    return (ConfPlace){ where, holds ? known_place(x, holds) : where, r->file,
                        r->at && r->at->heritage && where == r->at->decl };
}

static ConfAnswer ask_conforms(const Index *x, const Ref *r, const Scope *holds, const char *proto) {
    if (!x->outside || !x->outside->conforms) return CONF_UNKNOWN;
    const ConfPlace at = place_of(x, r, holds);
    return x->outside->conforms(x->outside->ctx, &at, r->written, proto);
}

static ConfName ask_name(const Index *x, const Ref *r) {
    ConfName n = {0};
    const ConfPlace at = x->outside ? place_of(x, r, NULL) : (ConfPlace){0};
    if (x->outside && x->outside->name && x->outside->name(x->outside->ctx, &at, r->written, &n)) return n;
    return (ConfName){ .is_protocol = CONF_UNKNOWN, .unknown = ALL_BITS, .supplies = BIT(R_COUNT) - 1 };
}

static ConfAnswer ask_same(const Index *x, const Ref *a, const Ref *b) {
    if (!x->outside || !x->outside->same_type) return CONF_UNKNOWN;
    const ConfPlace at = place_of(x, a, NULL), other = place_of(x, b, NULL);
    return x->outside->same_type(x->outside->ctx, &at, a->written, &other, b->written);
}

static ConfAnswer ask_is_class(const Index *x, const Ref *r) {
    if (!x->outside || !x->outside->is_class) return CONF_UNKNOWN;
    const ConfPlace at = place_of(x, r, NULL);
    return x->outside->is_class(x->outside->ctx, &at, r->written);
}

/* Legacy `protocol P: class` is equivalent to `AnyObject`: it implies none of the eight protocols and supplies nothing. */
static bool is_legacy_class_constraint(const Scope *at, const AstType *item) {
    return at && at->heritage && at->decl && at->decl->kind == DECL_PROTOCOL &&
           item->kind == TYPE_NAMED && !item->as.named.base && item->as.named.generic_arg_count == 0 &&
           same_name(item->as.named.name.name, "class");
}

static void protocol_bits(Index *x, Type *p);

/* `seen` holds the compositions behind aliases that were looked at: once more they add nothing. */
static uint32_t parts_bits(Index *x, Scope *at, const AstType *item, uint32_t *unknown, DsVec *seen) {
    item = strip(item);
    if (!item || item->kind == TYPE_SUPPRESSED || item->kind == TYPE_ANY) return 0;
    if (item->kind == TYPE_COMPOSITION) {
        uint32_t bits = 0;
        for (uint32_t i = 0; i < item->as.comp.type_count; i++) bits |= parts_bits(x, at, item->as.comp.types[i], unknown, seen);
        return bits;
    }
    Ref r = resolve(x, at, item, 0);
    if (r.kind == REF_SHAPE && r.written->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < seen->count; i++) if (seen->items[i] == r.written) return 0;
        ds_push(x->c, seen, (void *)(uintptr_t)r.written);
        return parts_bits(x, r.at, r.written, unknown, seen);
    }
    if (r.kind == REF_TYPE) {
        if (r.type->decl->kind != DECL_PROTOCOL) return 0;
        protocol_bits(x, r.type);
        *unknown |= r.type->unknown_bits;
        return r.type->bits;
    }
    if (r.kind == REF_FOREIGN && is_legacy_class_constraint(at, item)) return 0;
    if (r.kind != REF_FOREIGN) {
        *unknown |= ALL_BITS;
        return 0;
    }
    const ConfName n = ask_name(x, &r);
    *unknown |= n.unknown;
    const uint32_t compares = BIT(R_EQ) | BIT(R_HASH_INTO) | BIT(R_HASH_VALUE);
    return n.implies | ((n.supplies & ~n.supplies_certain) & compares ? EXOTIC : 0);
}

/* The protocols among the eight that a type with this item in its inheritance clause conforms to. */
static uint32_t item_bits(Index *x, Scope *at, const AstType *item, uint32_t *unknown) {
    DsVec seen = {0};
    return parts_bits(x, at, item, unknown, &seen);
}

/* `where Self: Q` of a protocol says the same as Q in its clause. */
static bool is_about_self(const AstGenericReq *r) {
    return r->kind == REQ_CONFORM && r->lhs && r->lhs->kind == TYPE_SELF;
}

static void protocol_bits(Index *x, Type *p) {
    if (p->bits_state != 0) return;
    p->bits_state = 1;
    const AstDecl *d = p->decl;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        p->bits |= item_bits(x, clause_of(x, p->own), d->as.type_decl.inherits[i], &p->unknown_bits);
    }
    const AstWhereClause *w = &d->as.type_decl.where_clause;
    for (uint32_t i = 0; i < w->req_count; i++) {
        if (!is_about_self(&w->reqs[i])) continue;
        p->bits |= item_bits(x, p->own, w->reqs[i].rhs, &p->unknown_bits);
    }
    p->unknown_bits &= ~p->bits;
    p->bits_state = 2;
}

/* Members that the extensions of a protocol, and of those it inherits, supply, and those that a class passes on. */
static void protocol_defaults(Index *x, Type *p);
static void class_defaults(Index *x, Type *t);
static bool inherits_inits(const DsCtx *c, const AstDecl *d);

/* `of`: the type that has the item in one of its clauses */
static void item_defaults(Index *x, const Type *of, Scope *at, const AstType *item, uint32_t *defaults, uint32_t *maybe) {
    item = strip(item);
    if (!item) return;
    if (item->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < item->as.comp.type_count; i++) {
            item_defaults(x, of, at, item->as.comp.types[i], defaults, maybe);
        }
        return;
    }
    if (item->kind != TYPE_NAMED) return;
    Ref r = resolve(x, at, item, 0);
    if (r.kind == REF_SHAPE && r.written->kind == TYPE_COMPOSITION && !is_circle(x, r.written)) {
        const Behind here = { r.written, x->behind };
        x->behind = &here;
        item_defaults(x, of, r.at, r.written, defaults, maybe);
        x->behind = here.up;
        return;
    }
    if (r.kind == REF_FOREIGN) {
        if (is_legacy_class_constraint(at, item)) return;
        const ConfName n = ask_name(x, &r);
        *defaults |= n.supplies_certain;
        *maybe |= n.supplies & ~n.supplies_certain;
        return;
    }
    if (r.kind != REF_TYPE) return;
    if (r.type->decl->kind == DECL_CLASS && of->decl->kind == DECL_CLASS) {
        class_defaults(x, r.type);
        uint32_t lost = r.type->hidden;     /* it is not looked at which places see such a member */
        if (!inherits_inits(x->c, of->decl)) lost |= BIT(R_DECODE);
        *defaults |= r.type->defaults & ~lost;
        *maybe |= r.type->maybe_defaults | (r.type->defaults & lost);
        return;
    }
    if (r.type->decl->kind != DECL_PROTOCOL) return;
    protocol_defaults(x, r.type);
    *defaults |= r.type->defaults;
    *maybe |= r.type->maybe_defaults;
}

static void protocol_defaults(Index *x, Type *p) {
    if (p->defaults_state != 0) return;
    p->defaults_state = 1;
    scan(x, p);
    p->defaults = p->written;
    p->maybe_defaults = p->maybe;
    for (uint32_t i = 0; i < R_COUNT; i++) {
        if (p->only_in[i]) p->maybe_defaults |= BIT(i);
    }
    const AstDecl *d = p->decl;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        item_defaults(x, p, clause_of(x, p->own), d->as.type_decl.inherits[i], &p->defaults, &p->maybe_defaults);
    }
    const AstWhereClause *w = &d->as.type_decl.where_clause;
    for (uint32_t i = 0; i < w->req_count; i++) {
        if (is_about_self(&w->reqs[i])) item_defaults(x, p, p->own, w->reqs[i].rhs, &p->defaults, &p->maybe_defaults);
    }
    p->defaults_state = 2;
}

/* What the clauses of a type and of its extensions lead to. */
static void clause_defaults(Index *x, const Type *t, uint32_t *defaults, uint32_t *maybe) {
    /* DistributedActor supplies equality and hash(into:) for the actor's identity. */
    if (t->decl->kind == DECL_ACTOR && (t->decl->mods & MOD_DISTRIBUTED))
        *defaults |= BIT(R_EQ) | BIT(R_HASH_INTO);
    for (uint32_t i = 0; i < t->decl->as.type_decl.inherit_count; i++) {
        item_defaults(x, t, clause_of(x, t->own), t->decl->as.type_decl.inherits[i], defaults, maybe);
    }
    for (uint32_t i = 0; i < t->extensions.count; i++) {
        Scope *ext = (Scope *)t->extensions.items[i];
        for (uint32_t k = 0; k < ext->decl->as.type_decl.inherit_count; k++) {
            item_defaults(x, t, clause_of(x, ext), ext->decl->as.type_decl.inherits[k], defaults, maybe);
        }
    }
}

static void class_defaults(Index *x, Type *t) {
    if (t->defaults_state != 0) return;
    t->defaults_state = 1;
    scan(x, t);
    t->defaults = t->written;
    t->maybe_defaults = t->maybe;
    for (uint32_t i = 0; i < R_COUNT; i++) {
        if (t->only_in[i]) t->maybe_defaults |= BIT(i);
    }
    clause_defaults(x, t, &t->defaults, &t->maybe_defaults);
    t->defaults_state = 2;
}

/* ---- Where a type states its conformances ---- */

static bool has_payload(const AstEnumCaseElem *e) {
    return e->has_assoc_params || e->assoc_count > 0;
}

/* An enum with cases, none of which has associated values. */
static bool is_plain_enum(const AstDecl *d) {
    if (d->kind != DECL_ENUM) return false;
    bool any = false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || m->kind != DECL_ENUM_CASE) continue;
        for (uint32_t k = 0; k < m->as.enum_case.elem_count; k++) {
            if (has_payload(&m->as.enum_case.elems[k])) return false;
            any = true;
        }
    }
    return any;
}

static bool has_raw_values(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        for (uint32_t k = 0; m && m->kind == DECL_ENUM_CASE && k < m->as.enum_case.elem_count; k++) {
            if (m->as.enum_case.elems[k].raw_value) return true;
        }
    }
    return false;
}

/* The raw type is the first item after the colon. A name from elsewhere is one if there are raw values. */
static bool find_raw_type(Index *x, const Type *t, Ref *out) {
    const AstDecl *d = t->decl;
    if (d->kind != DECL_ENUM || d->as.type_decl.inherit_count == 0) return false;
    Ref r = resolve(x, clause_of(x, t->own), d->as.type_decl.inherits[0], 0);
    *out = r;
    if (r.kind == REF_TYPE) return r.type->decl->kind != DECL_PROTOCOL;
    if (r.kind != REF_FOREIGN) return false;
    const ConfAnswer proto = ask_name(x, &r).is_protocol;
    return proto == CONF_NO || (proto == CONF_UNKNOWN && has_raw_values(d));
}

/* The item itself names the protocol, perhaps through a type alias: then nothing is implied. */
static uint32_t explicit_bits(Index *x, Scope *at, const AstType *item, int depth) {
    item = strip(item);
    if (!item || depth > MAX_DEPTH) return 0;
    if (item->kind == TYPE_COMPOSITION) {
        uint32_t bits = 0;
        for (uint32_t i = 0; i < item->as.comp.type_count; i++) {
            bits |= explicit_bits(x, at, item->as.comp.types[i], depth + 1);
        }
        return bits;
    }
    Ref r = resolve(x, at, item, 0);
    if (r.kind == REF_SHAPE && r.written->kind == TYPE_COMPOSITION && !is_circle(x, r.written)) {
        const Behind here = { r.written, x->behind };
        x->behind = &here;
        const uint32_t bits = explicit_bits(x, r.at, r.written, depth + 1);
        x->behind = here.up;
        return bits;
    }
    return r.kind == REF_FOREIGN ? ask_name(x, &r).says : 0;
}

static const AstAttr *item_actor(const DsCtx *c, const AstType *item) {
    if (!item || item->kind != TYPE_ATTRIBUTED) return NULL;
    for (uint32_t i = 0; i < item->as.attributed.attrs.count; i++) {
        const AstAttr *a = &item->as.attributed.attrs.items[i];
        if (conf_is_global_actor(c, a) || !is_plain_attr(c, a)) return a;
    }
    return NULL;
}

static void read_items(Index *x, Type *t, Scope *where, bool skip_first) {
    const AstDecl *d = where->decl;
    for (uint32_t i = skip_first ? 1 : 0; i < d->as.type_decl.inherit_count; i++) {
        const AstType *item = d->as.type_decl.inherits[i];
        if (item && item->kind == TYPE_SUPPRESSED) {
            const AstType *of = strip(item->as.unary.inner);
            t->no_copy |= of && of->kind == TYPE_NAMED && same_name(of->as.named.name.name, "Copyable");
            continue;
        }
        Scope *at = clause_of(x, where);
        uint32_t unknown = 0, said = explicit_bits(x, at, item, 0), bits = item_bits(x, at, item, &unknown);
        t->exotic |= (bits & EXOTIC) != 0;
        if (unknown && !t->unknown_item) t->unknown_item = item;
        t->stated_unknown |= unknown;
        for (uint32_t p = 0; p < P_COUNT; p++) {
            Stated *s = &t->stated[p];
            bool is_said = (said & BIT(p)) != 0;
            if (!(bits & BIT(p)) || (s->where && (!s->implied || !is_said))) continue;
            s->where = where;
            s->actor = item_actor(x->c, item);
            s->implied = !is_said;
        }
    }
}

static void find_stated(Index *x, Type *t) {
    if (t->stated_done) return;
    t->stated_done = true;
    Ref raw;
    bool has_raw = find_raw_type(x, t, &raw);
    read_items(x, t, t->own, has_raw);
    const bool implied_hash = (is_plain_enum(t->decl) && !t->no_copy) ||
                              (t->decl->kind == DECL_ACTOR && (t->decl->mods & MOD_DISTRIBUTED));
    for (uint32_t p = P_EQ; implied_hash && p <= P_HASH; p++) {
        if (!t->stated[p].where) t->stated[p] = (Stated){ t->own, NULL, true };
    }
    if (has_raw && !t->stated[P_RAW].where) t->stated[P_RAW] = (Stated){ t->own, NULL, true };
    for (uint32_t i = 0; i < t->extensions.count; i++) read_items(x, t, (Scope *)t->extensions.items[i], false);
    /* A protocol that is not named in the clause but follows from another one is implied. */
    for (uint32_t p = 0; p < P_COUNT; p++) {
        if (t->stated[p].where) t->stated_unknown &= ~BIT(p);
    }
}

/* ---- Does a type conform? ---- */

typedef struct Query {
    Index *x;
    Scope *where;       /* generic parameters have the constraints that hold here */
    uint32_t proto;
} Query;

static ConfAnswer type_conforms(const Query *q, Scope *at, const AstType *t, int depth);

static ConfAnswer both(ConfAnswer a, ConfAnswer b) {
    if (a == CONF_NO || b == CONF_NO) return CONF_NO;
    return a == CONF_UNKNOWN || b == CONF_UNKNOWN ? CONF_UNKNOWN : CONF_YES;
}

static bool same_path(const AstType *a, const AstType *b) {
    a = strip(a);
    b = strip(b);
    if (!a || !b) return a == b;
    if (a->kind != TYPE_NAMED || b->kind != TYPE_NAMED) return false;
    if (a->as.named.generic_arg_count > 0 || b->as.named.generic_arg_count > 0) return false;
    if (!sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
    return (!a->as.named.base && !b->as.named.base) || same_path(a->as.named.base, b->as.named.base);
}

typedef struct Constraint {
    const Query *q;
    const AstType *param;   /* `T` or `T.Element` */
    DsVec *same;            /* these are equal to each other, `param` is one of them */
    bool yes, unknown;
} Constraint;

static void add_constraint(Constraint *k, Scope *at, const AstType *item, int depth) {
    const Ref r = resolve(k->q->x, at, item, 0);
    if (r.kind == REF_TYPE && r.type->decl->kind != DECL_PROTOCOL) {    /* a class */
        ConfAnswer a = type_conforms(k->q, r.at, r.written, depth + 1);
        k->yes |= a == CONF_YES;
        k->unknown |= a == CONF_UNKNOWN;
        return;
    }
    uint32_t unknown = 0, bits = item_bits(k->q->x, at, item, &unknown);
    if (bits & BIT(k->q->proto)) k->yes = true;
    if (unknown & BIT(k->q->proto)) k->unknown = true;
}

/* The other side of `T == U` or `T == [Int]` */
static void add_equal(Constraint *k, Scope *at, const AstType *other, int depth) {
    const Ref r = resolve(k->q->x, at, other, depth);
    if (r.kind != REF_PARAM) {
        ConfAnswer a = type_conforms(k->q, at, other, depth + 1);
        k->yes |= a == CONF_YES;
        k->unknown |= a == CONF_UNKNOWN;
        return;
    }
    for (uint32_t i = 0; i < k->same->count; i++) {
        if (same_path((const AstType *)k->same->items[i], r.written)) return;
    }
    ds_push(k->q->x->c, k->same, (void *)(uintptr_t)strip(r.written));
}

static void read_conditions(Constraint *k, Scope *at, const AstGenericClause *g, const AstWhereClause *w, int depth) {
    for (uint32_t i = 0; g && i < g->param_count; i++) {
        const AstGenericParam *p = &g->params[i];
        if (k->param->as.named.base || !sv_eq(p->name.name, k->param->as.named.name.name)) continue;
        if (p->is_pack) k->unknown = true;
        else if (p->constraint) add_constraint(k, at, p->constraint, depth);
    }
    for (uint32_t i = 0; w && i < w->req_count; i++) {
        const AstGenericReq *r = &w->reqs[i];
        bool left = same_path(r->lhs, k->param);
        if (r->kind == REQ_CONFORM) {
            if (left) add_constraint(k, at, r->rhs, depth);
        } else if (left || same_path(r->rhs, k->param)) {
            add_equal(k, at, left ? r->rhs : r->lhs, depth);
        }
    }
}

/* `extension G<Int>` gives its parameters by position. */
static void read_extended_args(Constraint *k, Scope *ext, int depth) {
    const AstType *t = ext->extended;
    const AstGenericClause *g = &ext->type->decl->as.type_decl.generics;
    if (!t || t->kind != TYPE_NAMED || k->param->as.named.base) return;
    k->q->x->file = ext->extended_file;
    for (uint32_t i = 0; i < t->as.named.generic_arg_count && i < g->param_count; i++) {
        if (!sv_eq(g->params[i].name.name, k->param->as.named.name.name)) continue;
        ConfAnswer a = type_conforms(k->q, ext->extended_at, t->as.named.generic_args[i], depth + 1);
        k->yes |= a == CONF_YES;
        k->unknown |= a == CONF_UNKNOWN;
    }
}

static void read_all_conditions(Constraint *k, int depth) {
    for (Scope *s = k->q->where; s; s = s->up) {
        const AstDecl *d = s->decl;
        if (!d) continue;
        if (d->kind == DECL_EXTENSION && s->type) {
            read_conditions(k, s, NULL, &d->as.type_decl.where_clause, depth);
            read_extended_args(k, s, depth);
            for (Scope *o = s->type->own; o; o = o->up) {
                if (o->decl && is_type_decl(o->decl)) {
                    read_conditions(k, o, &o->decl->as.type_decl.generics, &o->decl->as.type_decl.where_clause, depth);
                }
            }
        } else if (is_type_decl(d)) {
            read_conditions(k, s, &d->as.type_decl.generics, &d->as.type_decl.where_clause, depth);
        } else if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
            read_conditions(k, s, &d->as.func_decl.generics, &d->as.func_decl.where_clause, depth);
        }
    }
}

static ConfAnswer param_conforms(const Query *q, const AstType *param, int depth) {
    DsVec same = {0};
    Constraint k = { .q = q, .same = &same };
    ds_push(q->x->c, &same, (void *)(uintptr_t)strip(param));
    for (uint32_t i = 0; i < same.count && !k.yes; i++) {
        k.param = (const AstType *)same.items[i];
        read_all_conditions(&k, depth);
        /* What the protocol of `T` says about `T.Element` is not looked up. */
        k.unknown |= k.param->as.named.base != NULL;
    }
    return k.yes ? CONF_YES : k.unknown ? CONF_UNKNOWN : CONF_NO;
}

/* The conditions of `ext`, for the arguments in a use of the type. */
static ConfAnswer conditions_hold(const Query *q, const Type *t, Scope *ext, const Ref *use, int depth) {
    const AstDecl *d = ext->decl;
    const AstGenericClause *g = &t->decl->as.type_decl.generics;
    if (gives_arguments(ext)) return CONF_UNKNOWN;
    ConfAnswer all = CONF_YES;
    for (uint32_t i = 0; i < d->as.type_decl.where_clause.req_count; i++) {
        const AstGenericReq *r = &d->as.type_decl.where_clause.reqs[i];
        const AstType *lhs = strip(r->lhs);
        uint32_t said = r->kind == REQ_CONFORM ? explicit_bits(q->x, ext, r->rhs, 0) : 0;
        if (said == 0 || !lhs || lhs->kind != TYPE_NAMED || lhs->as.named.base) return CONF_UNKNOWN;
        uint32_t index = 0;
        while (index < g->param_count && !sv_eq(g->params[index].name.name, lhs->as.named.name.name)) index++;
        if (index == g->param_count) return CONF_UNKNOWN;
        const AstType *arg = lhs;
        if (use->written && use->written->kind == TYPE_NAMED && use->written->as.named.generic_arg_count > 0) {
            if (use->written->as.named.generic_arg_count != g->param_count) return CONF_UNKNOWN;
            arg = use->written->as.named.generic_args[index];
        }
        for (uint32_t p = 0; p < P_COUNT; p++) {
            if (!(said & BIT(p))) continue;
            Query part = { q->x, q->where, p };
            all = both(all, type_conforms(&part, use->at, arg, depth + 1));
        }
    }
    return all;
}

static ConfAnswer superclass_conforms(const Query *q, const Type *t, int depth) {
    if (t->decl->kind != DECL_CLASS || t->decl->as.type_decl.inherit_count == 0) return CONF_NO;
    Ref r = resolve(q->x, clause_of(q->x, t->own), t->decl->as.type_decl.inherits[0], 0);
    if (r.kind != REF_TYPE || r.type->decl->kind != DECL_CLASS) return CONF_NO; /* others are read as items */
    return type_conforms(q, r.at, r.written, depth + 1);
}

static ConfAnswer nominal_conforms(const Query *q, const Ref *r, int depth) {
    Type *t = r->type;
    if (t->decl->kind == DECL_PROTOCOL) return CONF_NO;
    find_stated(q->x, t);
    Scope *where = t->stated[q->proto].where;
    if (where) {
        if (where->in_if && !t->own->in_if) return CONF_UNKNOWN;
        return has_conditions(where) ? conditions_hold(q, t, where, r, depth) : CONF_YES;
    }
    if ((t->stated_unknown & BIT(q->proto)) || t->unclear) return CONF_UNKNOWN;
    return superclass_conforms(q, t, depth);
}

static ConfAnswer shape_conforms(const Query *q, Scope *at, const AstType *t, int depth) {
    bool by_parts = ((EH | COD) & BIT(q->proto)) != 0;
    switch (t->kind) {
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY:
            return by_parts ? type_conforms(q, at, t->as.unary.inner, depth + 1) : CONF_NO;
        case TYPE_DICT:
            if (!by_parts) return CONF_NO;
            return both(type_conforms(q, at, t->as.dict.key, depth + 1), type_conforms(q, at, t->as.dict.value, depth + 1));
        case TYPE_TUPLE: case TYPE_FUNC: case TYPE_METATYPE: case TYPE_EXISTENTIAL: case TYPE_ANY: return CONF_NO;
        default: return CONF_UNKNOWN;
    }
}

static ConfAnswer type_conforms(const Query *q, Scope *at, const AstType *t, int depth) {
    if (depth > MAX_DEPTH) return CONF_UNKNOWN;
    Ref r = resolve(q->x, at, t, depth);
    switch (r.kind) {
        case REF_TYPE: return nominal_conforms(q, &r, depth);
        case REF_PARAM: return param_conforms(q, r.written, depth);
        case REF_SHAPE: return shape_conforms(q, r.at, r.written, depth);
        case REF_FOREIGN: return ask_conforms(q->x, &r, q->where, conf_protocol_names[q->proto]);
        case REF_UNKNOWN: break;
    }
    /* The files alone leave open which declaration is meant; with everything around it the name has one meaning. */
    r = foreign(q->x, strip(t), at);
    return ask_conforms(q->x, &r, q->where, conf_protocol_names[q->proto]);
}

/* Can the requirements that hold at `s` make a generic parameter one certain type? */
static bool may_fix_params(const Scope *s) {
    for (; s; s = s->decl && s->decl->kind == DECL_EXTENSION && s->type ? s->type->own : s->up) {
        const AstDecl *d = s->decl;
        if (!d || !(is_type_decl(d) || d->kind == DECL_EXTENSION)) continue;
        const AstType *extended = d->kind == DECL_EXTENSION ? strip(d->as.type_decl.ext_type) : NULL;
        if (extended && (extended->kind != TYPE_NAMED || extended->as.named.generic_arg_count > 0)) return true;
        const AstWhereClause *w = &d->as.type_decl.where_clause;
        for (uint32_t i = 0; i < w->req_count; i++) {
            if (w->reqs[i].kind != REQ_CONFORM) return true;
        }
    }
    return false;
}

static ConfAnswer fact_is_optional(void *ctx, const AstDecl *where, const AstDecl *holds, const AstType *type,
                                   const AstType **wrapped) {
    Index *x = (Index *)ctx;
    *wrapped = NULL;
    Scope *at = scope_of(x, where), *in = scope_of(x, holds);
    if (!at || !in) return CONF_UNKNOWN;
    Ref r = resolve(x, at, type, 0);
    /* Behind an alias names may mean something else than here, and a parameter an argument of another type. */
    const bool here = r.written == strip(type);
    const ConfOutside *outside = x->outside && x->outside->is_optional ? x->outside : NULL;
    switch (r.kind) {
        case REF_TYPE: return CONF_NO;
        case REF_SHAPE:
            if (r.written->kind != TYPE_OPTIONAL && r.written->kind != TYPE_IUO) return CONF_NO;
            if (!here) break;
            *wrapped = r.written->as.unary.inner;
            return CONF_YES;
        case REF_PARAM:
            if (here && !r.written->as.named.base && !may_fix_params(in)) return CONF_NO;
            break;
        case REF_FOREIGN: {
            const ConfPlace place = place_of(x, &r, in);
            return outside ? outside->is_optional(outside->ctx, &place, r.written, wrapped) : CONF_UNKNOWN;
        }
        case REF_UNKNOWN: break;
    }
    /* The declarations know these places too, or nobody can say. */
    const ConfPlace place = { outside ? known_place(x, at) : NULL, outside ? known_place(x, in) : NULL, at->file, false };
    if (!outside || place.where != decl_at(at) || place.holds != decl_at(in)) return CONF_UNKNOWN;
    return outside->is_optional(outside->ctx, &place, type, wrapped);
}

static ConfAnswer fact_conforms(void *ctx, const AstDecl *where, const AstType *type, const char *proto) {
    Index *x = (Index *)ctx;
    Scope *s = scope_of(x, where);
    if (where && !s) return CONF_UNKNOWN;
    /* The types of stored properties and cases are written in the type, also if an extension states the conformance. */
    Scope *at = s && s->decl && s->decl->kind == DECL_EXTENSION && s->type ? s->type->own : s;
    for (uint32_t p = 0; p < P_COUNT; p++) {
        if (strcmp(proto, conf_protocol_names[p]) != 0) continue;
        Query q = { x, s, p };
        return type_conforms(&q, at, type, 0);
    }
    if (strcmp(proto, "Codable") != 0) return CONF_UNKNOWN;
    return both(fact_conforms(ctx, where, type, "Encodable"), fact_conforms(ctx, where, type, "Decodable"));
}

static ConfAnswer fact_is_class(void *ctx, const AstDecl *where, const AstType *type) {
    Index *x = (Index *)ctx;
    Scope *s = scope_of(x, where);
    if (where && !s) return CONF_UNKNOWN;
    Ref r = resolve(x, s, type, 0);
    if (r.kind == REF_TYPE) return r.type->decl->kind == DECL_CLASS ? CONF_YES : CONF_NO;
    return r.kind == REF_FOREIGN ? ask_is_class(x, &r) : CONF_UNKNOWN;
}

/* The type that a literal has by itself, unless the module changes what literals mean. */
static AstType *literal_type(Index *x, const AstExpr *e) {
    static const struct { AstExprKind kind; const char *type, *alias; } k_literals[] = {
        { EXPR_INT, "Int", "IntegerLiteralType" }, { EXPR_FLOAT, "Double", "FloatLiteralType" },
        { EXPR_STRING, "String", "StringLiteralType" }, { EXPR_STRING_INTERP, "String", "StringLiteralType" },
        { EXPR_BOOL, "Bool", "BooleanLiteralType" },
    };
    if (e && e->kind == EXPR_PREFIX && same_name(e->as.op_expr.op, "-") && e->as.op_expr.rhs &&
        (e->as.op_expr.rhs->kind == EXPR_INT || e->as.op_expr.rhs->kind == EXPR_FLOAT)) {
        e = e->as.op_expr.rhs;
    }
    for (size_t i = 0; e && i < sizeof(k_literals) / sizeof(k_literals[0]); i++) {
        if (k_literals[i].kind != e->kind) continue;
        StrView name = sv_from_cstr(k_literals[i].type);
        if (first_entry(x, &x->any_key, name) || first_entry(x, NULL, sv_from_cstr(k_literals[i].alias))) return NULL;
        return ds_named_type(x->c, name, NULL, 0, e->loc);
    }
    return NULL;
}

static AstType *fact_binding_type(void *ctx, const AstDecl *in, const AstPatternBinding *b) {
    Index *x = (Index *)ctx;
    if (b->type) return b->type;
    AstType *t = b->init && x->ds && x->ds->expr_type ? x->ds->expr_type(x->ds->ctx, b->init) : NULL;
    if (!t) t = literal_type(x, b->init);
    if (!t && x->outside && x->outside->binding_type) t = x->outside->binding_type(x->outside->ctx, in, b);
    return t;
}

static bool fact_check_later(void *ctx, const ConfPart *part) {
    const ConfOutside *outside = ((const Index *)ctx)->outside;
    return outside && outside->check_later && outside->check_later(outside->ctx, part);
}

static Index *new_index(Arena *arena, SourceFile *const *files, uint32_t file_count, const ConfOutside *outside) {
    Index *x = ARENA_ALLOC(arena, Index);
    x->arena = arena;
    x->files = files;
    x->file_count = file_count;
    x->outside = outside;
    x->ds = ds_facts_from_files(arena, files, file_count);
    ds_init(&x->scratch, arena, x->ds);
    x->c = &x->scratch;
    x->facts = (ConfFacts){ x, fact_conforms, fact_binding_type, fact_is_class, fact_is_optional, fact_check_later };
    index_files(x);
    return x;
}

const ConfFacts *conf_facts_from_files(Arena *arena, SourceFile *const *files, uint32_t file_count,
                                       const ConfOutside *outside) {
    return &new_index(arena, files, file_count, outside)->facts;
}

/* ---- Type aliases that name themselves ---- */

/* Every name in a written type, with the scope left to the caller. Parts of an array's length are expressions: no names. */
static void each_name(const AstType *t, void (*see)(void *ctx, const AstType *named), void *ctx) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_NAMED:
            see(ctx, t);
            each_name(t->as.named.base, see, ctx);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) each_name(t->as.named.generic_args[i], see, ctx);
            break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: each_name(t->as.unary.inner, see, ctx); break;
        case TYPE_DICT: each_name(t->as.dict.key, see, ctx); each_name(t->as.dict.value, see, ctx); break;
        case TYPE_INLINE_ARRAY: each_name(t->as.inline_array.elem_type, see, ctx); break;
        case TYPE_TUPLE: for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) each_name(t->as.tuple.elems[i].type, see, ctx); break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) each_name(t->as.func.params[i], see, ctx);
            each_name(t->as.func.throws_type, see, ctx);
            each_name(t->as.func.ret_type, see, ctx);
            break;
        case TYPE_COMPOSITION: for (uint32_t i = 0; i < t->as.comp.type_count; i++) each_name(t->as.comp.types[i], see, ctx); break;
        case TYPE_ATTRIBUTED: each_name(t->as.attributed.inner, see, ctx); break;
        case TYPE_METATYPE: each_name(t->as.metatype.base, see, ctx); break;
        default: break;
    }
}

/* First by names alone, without scopes: an alias whose name does not lead back to itself is in no circle. Nearly every
 * module ends here, at the price of a look at its aliases, which the parser keeps in a list. */
typedef struct AliasName {
    StrView name;
    uint32_t open;              /* names of aliases that it mentions and that may still lead somewhere */
    struct AliasUse *used_by;
} AliasName;
typedef struct AliasUse { AliasName *by; struct AliasUse *next; } AliasUse;
typedef struct AliasNames { Arena *arena; AliasName **slots; uint32_t mask; AliasName *now; } AliasNames;

static AliasName *alias_name(AliasNames *a, StrView name, bool make) {
    uint32_t i = sv_hash(name) & a->mask;
    while (a->slots[i] && !sv_eq(a->slots[i]->name, name)) i = (i + 1) & a->mask;
    if (!a->slots[i] && make) {
        a->slots[i] = ARENA_ALLOC(a->arena, AliasName);
        *a->slots[i] = (AliasName){ .name = name };
    }
    return a->slots[i];
}

static void note_use(void *ctx, const AstType *named) {
    AliasNames *a = (AliasNames *)ctx;
    AliasName *to = alias_name(a, named->as.named.name.name, false);
    if (!to) return;
    AliasUse *u = ARENA_ALLOC(a->arena, AliasUse);
    *u = (AliasUse){ a->now, to->used_by };
    to->used_by = u;
    a->now->open++;
}

static bool names_may_circle(Arena *arena, SourceFile *const *files, uint32_t file_count) {
    uint32_t count = 0, size = 8, done = 0, names = 0;
    for (uint32_t f = 0; f < file_count; f++) count += files[f]->alias_count;
    if (!count) return false;
    while (size < count * 2) size *= 2;
    AliasNames a = { .arena = arena, .slots = ARENA_ALLOC_N(arena, AliasName *, size), .mask = size - 1 };
    AliasName **settled = ARENA_ALLOC_N(arena, AliasName *, count);
    for (uint32_t f = 0; f < file_count; f++)
        for (uint32_t i = 0; i < files[f]->alias_count; i++) (void)alias_name(&a, files[f]->aliases[i]->as.alias_decl.name.name, true);
    for (uint32_t f = 0; f < file_count; f++) {
        for (uint32_t i = 0; i < files[f]->alias_count; i++) {
            const AstDecl *d = files[f]->aliases[i];
            a.now = alias_name(&a, d->as.alias_decl.name.name, false);
            each_name(d->as.alias_decl.aliased_type, note_use, &a);
        }
    }
    uint32_t ends = 0;
    for (uint32_t i = 0; i < size; i++) {
        if (!a.slots[i]) continue;
        names++;
        if (!a.slots[i]->open) settled[ends++] = a.slots[i];
    }
    for (; done < ends; done++)
        for (AliasUse *u = settled[done]->used_by; u; u = u->next)
            if (!--u->by->open) settled[ends++] = u->by;
    return ends < names;
}

/* Then with scopes, as the language looks names up. */
typedef struct Circle {
    Index *x;
    Entry *at;                  /* the alias whose type is looked at */
    ConfFoundAlias found;
    void *ctx;
    bool any;
} Circle;

static void visit_alias(Circle *c, Entry *e);

static bool is_own_param(const Entry *e, StrView name) {
    const AstGenericClause *g = &e->decl->as.alias_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) if (sv_eq(g->params[i].name.name, name)) return true;
    return false;
}

/* The alias of the files that a name means. A generic parameter hides a member of its name. */
static Entry *alias_meant(Index *x, const Entry *from, const AstType *t) {
    bool several = false;
    const StrView name = t->as.named.name.name;
    Entry *e = NULL;
    if (t->as.named.base) {
        const Ref base = resolve(x, from->scope, t->as.named.base, 0);
        if (base.kind == REF_TYPE) e = only_entry(x, base.type, name, from->file, &several);
    } else {
        if (is_own_param(from, name)) return NULL;
        for (Scope *s = from->scope; s && !e; s = s->up) {
            const Scope *owner = s->decl && s->decl->kind == DECL_EXTENSION && s->type ? s->type->own : s;
            if (declares_param(owner->decl, name)) return NULL;
            e = only_entry(x, container(s), name, from->file, &several);
        }
        if (!e) e = only_entry(x, NULL, name, from->file, &several);
    }
    return e && !several && !e->type ? e : NULL;
}

static void visit_name(void *ctx, const AstType *named) {
    Circle *c = (Circle *)ctx;
    Entry *e = alias_meant(c->x, c->at, named);
    if (e) visit_alias(c, e);
}

static void visit_alias(Circle *c, Entry *e) {
    if (e->state == ALIAS_SETTLED) return;
    if (e->state == ALIAS_OPEN) {
        if (!e->told) c->found(c->ctx, e->decl, e->file);
        e->told = c->any = true;
        return;
    }
    Entry *before = c->at;
    e->state = ALIAS_OPEN;
    c->at = e;
    each_name(e->decl->as.alias_decl.aliased_type, visit_name, c);
    c->at = before;
    e->state = ALIAS_SETTLED;
}

bool conf_alias_circles(Arena *arena, SourceFile *const *files, uint32_t file_count, ConfFoundAlias found, void *ctx) {
    if (!names_may_circle(arena, files, file_count)) return false;
    Index *x = new_index(arena, files, file_count, NULL);
    Circle c = { .x = x, .found = found, .ctx = ctx };
    for (uint32_t i = 0; i < x->aliases.count; i++) visit_alias(&c, (Entry *)x->aliases.items[i]);
    return c.any;
}

/* ---- The subject of a derivation ---- */

void conf_add_member_in(DsCtx *c, ConfDerived *d, AstDecl *home, AstDecl *member, const char *requirement) {
    /* The lists always have room for the next power of two. */
    uint32_t n = d->member_count;
    if ((n & (n - 1)) == 0) {
        uint32_t cap = n ? n * 2 : 1;
        AstDecl **members = ARENA_ALLOC_N(c->arena, AstDecl *, cap);
        const char **requirements = ARENA_ALLOC_N(c->arena, const char *, cap);
        AstDecl **homes = ARENA_ALLOC_N(c->arena, AstDecl *, cap);
        if (n > 0) {
            memcpy(members, d->members, sizeof(*members) * n);
            memcpy(requirements, d->requirements, sizeof(*requirements) * n);
            memcpy(homes, d->homes, sizeof(*homes) * n);
        }
        d->members = members;
        d->requirements = requirements;
        d->homes = homes;
    }
    d->members[n] = member;
    d->requirements[n] = requirement;
    d->homes[n] = home == d->where ? NULL : home;
    d->member_count = n + 1;
}

void conf_add_member(DsCtx *c, ConfDerived *d, AstDecl *member, const char *requirement) {
    conf_add_member_in(c, d, NULL, member, requirement);
}

typedef struct Subject {
    ConfSubject s;
    const char *problem;        /* why the stored properties are not certain, or NULL */
    SrcLoc problem_loc;
} Subject;

typedef struct Parts {
    DsCtx *c;
    DsVec stored, decls;
    Subject *out;
} Parts;

static const AstAttr *custom_attr(const DsCtx *c, const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (!is_plain_attr(c, &d->attrs.items[i])) return &d->attrs.items[i];
    }
    return NULL;
}

static void doubt(Parts *p, SrcLoc loc, const char *why) {
    if (p->out->problem) return;
    p->out->problem = why;
    p->out->problem_loc = loc;
}

static void add_stored(Parts *p, const AstPatternBinding *b, AstDecl *d) {
    if (sv_starts_with_cstr(b->pattern->as.ident.name, "$__lazy_storage_$_")) return;
    AstPatternBinding *copy = ARENA_ALLOC(p->c->arena, AstPatternBinding);
    *copy = *b;
    ds_push(p->c, &p->stored, copy);
    ds_push(p->c, &p->decls, d);
}

/* `var (a, b): (Int, Int) = (1, 2)` stores two properties. */
static void split_pattern(Parts *p, const AstPattern *pat, AstType *type, AstExpr *init, AstDecl *d) {
    pat = plain_pattern(pat);
    if (!pat || pat->kind == PAT_WILDCARD) return;
    if (pat->kind == PAT_IDENT) {
        AstPattern *name = ARENA_ALLOC(p->c->arena, AstPattern);
        *name = *pat;
        AstPatternBinding b = { .pattern = name, .type = type, .init = init };
        add_stored(p, &b, d);
        return;
    }
    if (pat->kind != PAT_TUPLE) {
        doubt(p, pat->loc, "a pattern of stored properties is not known");
        return;
    }
    uint32_t n = pat->as.tuple.elem_count;
    const AstType *t = type;
    bool typed = t && t->kind == TYPE_TUPLE && t->as.tuple.elem_count == n;
    bool valued = init && init->kind == EXPR_TUPLE && init->as.tuple.elem_count == n;
    for (uint32_t i = 0; i < n; i++) {
        split_pattern(p, pat->as.tuple.elems[i].pat, typed ? t->as.tuple.elems[i].type : NULL,
                      valued ? init->as.tuple.elems[i].value : NULL, d);
    }
}

static void add_properties(Parts *p, AstDecl *d) {
    if (is_static(d) || (d->mods & MOD_LAZY)) return; /* the storage of `lazy var` counts for no derived member */
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        if (!is_stored(b)) continue;
        if (custom_attr(p->c, d)) doubt(p, d->loc, "a property has a wrapper or macro that is not expanded");
        const AstPattern *pat = plain_pattern(b->pattern);
        if (pat && pat->kind == PAT_IDENT && pat == b->pattern) add_stored(p, b, d);
        else split_pattern(p, pat, b->type, b->init, d);
    }
}

#define ACCESS_MODS (MOD_PUBLIC | MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE | MOD_OPEN)

/* In `public extension A { struct B {} }` the type B is public without saying so. */
static uint64_t written_access(const Type *t) {
    uint64_t access = t->decl->mods & ACCESS_MODS;
    const Scope *up = t->own->up;
    if (access || !up || !up->decl || up->decl->kind != DECL_EXTENSION) return access;
    access = up->decl->mods & ACCESS_MODS;
    return access == MOD_PRIVATE ? MOD_FILEPRIVATE : access;
}

/* Does the class get all initializers of its superclass? If it is not certain: no. */
static bool inherits_inits(const DsCtx *c, const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m) continue;
        if (m->kind == DECL_IF_CONFIG || m->kind == DECL_POUND_EXPR) return false;
        if (m->kind == DECL_INIT && !(m->mods & MOD_CONVENIENCE)) return false;
        if ((m->kind != DECL_VAR && m->kind != DECL_LET) || is_static(m) || (m->mods & MOD_LAZY)) continue;
        if (custom_attr(c, m)) return false;
        for (uint32_t k = 0; k < m->as.var_decl.binding_count; k++) {
            const AstPatternBinding *b = &m->as.var_decl.bindings[k];
            const bool empty = m->kind == DECL_VAR && b->type && (b->type->kind == TYPE_OPTIONAL || b->type->kind == TYPE_IUO);
            if (is_stored(b) && !b->init && !empty) return false;
        }
    }
    return !custom_attr(c, d);
}

static ConfAnswer class_init_throws(Index *x, const Type *t, int depth);

/* The class that `t` names first, where a protocol can stand too. */
static ConfAnswer find_superclass(Index *x, const Type *t, Ref *out) {
    const AstDecl *d = t->decl;
    memset(out, 0, sizeof(*out));
    if (d->kind != DECL_CLASS || d->as.type_decl.inherit_count == 0) return CONF_NO;
    *out = resolve(x, clause_of(x, t->own), d->as.type_decl.inherits[0], 0);
    if (out->kind == REF_TYPE && out->type->decl->kind == DECL_CLASS) return CONF_YES;
    if (out->kind == REF_TYPE && out->type->decl->kind == DECL_PROTOCOL) return CONF_NO;
    return out->kind == REF_FOREIGN ? ask_is_class(x, out) : CONF_UNKNOWN;
}

static ConfAnswer superclass_init_throws(Index *x, const Type *t, int depth) {
    Ref super;
    ConfAnswer has = find_superclass(x, t, &super);
    if (has != CONF_YES) return has;
    if (super.kind == REF_TYPE) return class_init_throws(x, super.type, depth + 1);
    if (super.kind != REF_FOREIGN || !x->outside || !x->outside->init_throws) return CONF_UNKNOWN;
    const ConfPlace at = place_of(x, &super, NULL);
    return x->outside->init_throws(x->outside->ctx, &at, super.written);
}

/* Does the `init()` of the class throw? Not known if there is none, or if it is not clear which one a call finds. */
static ConfAnswer class_init_throws(Index *x, const Type *t, int depth) {
    if (depth > MAX_DEPTH || t->shape_in_if) return CONF_UNKNOWN;
    const AstDecl *d = t->decl, *found = NULL;
    if (custom_attr(x->c, d)) return CONF_UNKNOWN;
    bool any = false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m) continue;
        if (m->kind == DECL_IF_CONFIG || m->kind == DECL_POUND_EXPR) return CONF_UNKNOWN;
        if (m->kind != DECL_INIT || (m->mods & MOD_CONVENIENCE)) continue;
        any = true;
        if (m->as.func_decl.param_count > 0) {
            bool all = true;
            for (uint32_t k = 0; k < m->as.func_decl.param_count; k++) all &= m->as.func_decl.params[k].default_val != NULL;
            if (all) return CONF_UNKNOWN;
        } else {
            if (found) return CONF_UNKNOWN;
            found = m;
        }
    }
    if (!any) return superclass_init_throws(x, t, depth);
    if (!found || found->attrs.count > 0 || found->as.func_decl.generics.param_count > 0) return CONF_UNKNOWN;
    if (found->mods & (MOD_ASYNC | MOD_PRIVATE | MOD_FILEPRIVATE)) return CONF_UNKNOWN;
    if (found->as.func_decl.failable.len > 0) return CONF_UNKNOWN;
    return (found->mods & MOD_THROWS) ? CONF_YES : CONF_NO;
}

static ConfAnswer superclass_has(Index *x, const Type *t, uint32_t proto) {
    Ref super;
    const ConfAnswer has = find_superclass(x, t, &super);
    if (has != CONF_YES) return has;
    const Query q = { x, t->own, proto };
    return type_conforms(&q, super.at, super.written, 0);
}

static ConfSuperclass describe_superclass(Index *x, const Type *t) {
    ConfSuperclass out = { CONF_NO, CONF_NO, CONF_NO, CONF_NO };
    Ref super;
    out.exists = find_superclass(x, t, &super);
    if (out.exists == CONF_NO) return out;
    if (out.exists == CONF_UNKNOWN) return (ConfSuperclass){ CONF_UNKNOWN, CONF_UNKNOWN, CONF_UNKNOWN, CONF_UNKNOWN };
    out.init_throws = superclass_init_throws(x, t, 0);
    out.encodable = superclass_has(x, t, P_EN);
    out.decodable = superclass_has(x, t, P_DE);
    return out;
}

static void collect(Index *x, DsCtx *c, const Type *t, Subject *out) {
    memset(out, 0, sizeof(*out));
    Parts parts = { .c = c, .out = out };
    DsVec cases = {0}, extensions = {0};
    AstDecl *d = t->decl;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        AstDecl *m = d->as.type_decl.members[i];
        if (!m) continue;
        if (m->kind == DECL_VAR || m->kind == DECL_LET) add_properties(&parts, m);
        for (uint32_t k = 0; m->kind == DECL_ENUM_CASE && k < m->as.enum_case.elem_count; k++) {
            ds_push(c, &cases, &m->as.enum_case.elems[k]);
        }
    }
    for (uint32_t i = 0; i < t->extensions.count; i++) ds_push(c, &extensions, ((Scope *)t->extensions.items[i])->decl);
    ConfSubject *s = &out->s;
    s->decl = d;
    s->noncopyable = t->no_copy;
    s->file = t->own->file < x->file_count ? x->files[t->own->file] : NULL;
    s->stored = (AstPatternBinding **)parts.stored.items;
    s->stored_decls = (AstDecl **)parts.decls.items;
    s->stored_count = parts.stored.count;
    s->cases = (AstEnumCaseElem **)cases.items;
    s->case_count = cases.count;
    s->extensions = (AstDecl **)extensions.items;
    s->extension_count = extensions.count;
    Ref raw;
    if (find_raw_type(x, t, &raw)) s->raw_type = raw.written;
    s->access = written_access(t);
    DsVec parents = {0};
    for (const Scope *up = t->own->up; up; up = up->up) {
        if (!up->type) continue;
        ds_push(c, &parents, up->type->decl);
        if (up->decl != up->type->decl) up = up->type->own;     /* go on with what surrounds the extended type */
    }
    s->parents = (AstDecl **)parents.items;
    s->parent_count = parents.count;
    s->superclass = describe_superclass(x, t);
}

/* ---- Decisions ---- */

typedef struct Job {
    Index *x;
    DsCtx *c;
    const ConfFacts *facts;
    ConfDerivedList *out;
    Type *t;
    Subject subject;
    bool collected;
    uint32_t defaults, maybe_defaults;  /* members that protocols supply */
} Job;

static bool refuse(Job *j, SrcLoc loc, const char *why) {
    return ds_refuse(j->c, PASS, loc, why);
}

static const AstType *raw_value_annotation(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || (m->kind != DECL_VAR && m->kind != DECL_LET) || is_static(m)) continue;
        for (uint32_t k = 0; k < m->as.var_decl.binding_count; k++) {
            const AstPattern *p = plain_pattern(m->as.var_decl.bindings[k].pattern);
            if (p && p->kind == PAT_IDENT && same_name(p->as.ident.name, "rawValue"))
                return m->as.var_decl.bindings[k].type;
        }
    }
    return NULL;
}

/* A computed raw value can be in another file. Use the scope of the
 * annotation and skip extensions whose members depend on conditions. */
static const AstType *raw_value_type(Type *t, Scope **at) {
    *at = t->own;
    const AstType *type = raw_value_annotation(t->decl);
    for (uint32_t i = 0; !type && i < t->extensions.count; i++) {
        Scope *ext = (Scope *)t->extensions.items[i];
        if (ext->in_if || has_conditions(ext)) continue;
        *at = ext;
        type = raw_value_annotation(ext->decl);
    }
    return type;
}

/* Is there a library member that codes what has such a raw value? */
static ConfAnswer raw_value_is_coded(Job *j, uint32_t proto) {
    Ref raw;
    if (!find_raw_type(j->x, j->t, &raw)) {
        Scope *scope;
        const AstType *type = raw_value_type(j->t, &scope);
        if (!type) return CONF_UNKNOWN;
        const uint32_t saved = j->x->file;
        j->x->file = scope->file;
        raw = resolve(j->x, scope, type, 0);
        j->x->file = saved;
    }
    if (raw.kind == REF_UNKNOWN || raw.kind == REF_PARAM) return CONF_UNKNOWN;
    if (raw.kind != REF_FOREIGN) return CONF_NO;
    const ConfOutside *o = j->x->outside;
    if (!o || !o->codes_raw_value) return CONF_UNKNOWN;
    const ConfPlace at = place_of(j->x, &raw, NULL);
    return o->codes_raw_value(o->ctx, &at, raw.written, conf_requirement_names[proto == P_EN ? R_ENCODE : R_DECODE]);
}

static ConfAnswer conditions_cover(Index *x, const Scope *member_in, const Scope *conf_where);

/* Requirements of `proto` that the standard library meets for a type with a raw value. */
static bool library_supplies(Job *j, uint32_t proto, bool custom_hash, uint32_t *supplied) {
    *supplied = 0;
    Type *t = j->t;
    if (t->exotic && !custom_hash && (proto == P_EQ || proto == P_HASH)) {
        return refuse(j, t->decl->loc, "an extension of a protocol of the type may compare its values");
    }
    if (!t->stated[P_RAW].where && !(t->stated_unknown & BIT(P_RAW))) return true;
    if (proto != P_EQ && proto != P_HASH && proto != P_EN && proto != P_DE) return true;
    if (!t->stated[P_RAW].where) return refuse(j, t->decl->loc, "whether the type has a raw value is not known");
    if (has_conditions(t->stated[P_RAW].where)) {
        /* A default through RawRepresentable must cover the entire conformance being synthesized. */
        if (conditions_cover(j->x, t->stated[P_RAW].where, t->stated[proto].where) == CONF_NO) return true;
        return refuse(j, t->decl->loc, "the type has a raw value under conditions only");
    }
    if (proto == P_EQ || proto == P_HASH) {
        /* The defaults in RawRepresentable require the same conformance on
         * RawValue. A wrapper with its own hash(into:) may need hashValue
         * even when its underlying storage cannot be hashed. */
        Scope *at;
        const AstType *type = raw_value_type(t, &at);
        if (type) {
            const Query q = { j->x, t->stated[proto].where, proto };
            const uint32_t saved = j->x->file;
            j->x->file = at->file;
            const ConfAnswer meets = type_conforms(&q, at, type, 0);
            j->x->file = saved;
            if (meets == CONF_NO) return true;
        }
        *supplied = k_needs[proto];
        return true;
    }
    ConfAnswer coded = raw_value_is_coded(j, proto);
    if (coded == CONF_UNKNOWN) return refuse(j, t->decl->loc, "how the raw value is coded is not known");
    if (coded == CONF_YES) *supplied = k_needs[proto];
    return true;
}

static bool can_derive(const AstDecl *d, uint32_t proto) {
    switch (proto) {
        case P_EQ: return d->kind == DECL_STRUCT || d->kind == DECL_ENUM;
        /* A class can supply either hashing requirement and derive the other. */
        case P_HASH: return d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_CLASS || d->kind == DECL_ACTOR;
        case P_EN: case P_DE: return d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_CLASS;
        default: return d->kind == DECL_ENUM;
    }
}

typedef bool (*Derive)(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);

static const Derive k_derive[P_COUNT] = {
    conf_derive_equatable, conf_derive_hashable, conf_derive_comparable, conf_derive_case_iterable,
    conf_derive_raw_representable, conf_derive_coding_key, conf_derive_encodable, conf_derive_decodable,
};

static bool met_by_hand(const Type *t, uint32_t requirement, const Scope *where, uint32_t defaults) {
    return ((t->written | defaults) & BIT(requirement)) || t->only_in[requirement] == where;
}

static int requirement_index(const char *name) {
    for (int i = 0; name && i < R_COUNT; i++) {
        if (strcmp(conf_requirement_names[i], name) == 0) return i;
    }
    return -1;
}

/* What is written by hand is not derived as well, and a helper type is made once. */
static void drop_written(Job *j, ConfDerived *d, uint32_t start, uint32_t met) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < d->member_count; i++) {
        int r = requirement_index(d->requirements[i]);
        bool drop = r >= 0 && (met & BIT((uint32_t)r));
        const AstDecl *m = d->members[i];
        for (uint32_t k = start; !drop && !d->requirements[i] && m->kind == DECL_ENUM && k < j->out->count; k++) {
            const ConfDerived *o = &j->out->items[k];
            for (uint32_t n = 0; n < o->member_count; n++) {
                const AstDecl *other = o->members[n];
                drop |= !o->requirements[n] && other->kind == DECL_ENUM &&
                        sv_eq(other->as.type_decl.name.name, m->as.type_decl.name.name);
            }
        }
        if (drop) continue;
        d->members[kept] = d->members[i];
        d->homes[kept] = d->homes[i];
        d->requirements[kept++] = d->requirements[i];
    }
    d->member_count = kept;
}

static void push_derived(Job *j, const ConfDerived *d) {
    ConfDerivedList *l = j->out;
    if (l->count == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 16;
        ConfDerived *items = ARENA_ALLOC_N(j->c->arena, ConfDerived, cap);
        if (l->count > 0) memcpy(items, l->items, sizeof(*items) * l->count);
        l->items = items;
        l->cap = cap;
    }
    l->items[l->count++] = *d;
}

static bool check_type(Job *j, uint32_t proto, bool by_hand) {
    Type *t = j->t;
    const AstDecl *d = t->decl;
    if (t->own->in_if) return refuse(j, d->loc, "a `#if` decides whether the type exists");
    if (t->unclear) return refuse(j, d->loc, "a `#if` or an unclear extension may state more conformances");
    if (t->shape_in_if) return refuse(j, d->loc, "a `#if` decides what the type contains");
    if (t->has_macro) return refuse(j, d->loc, "a macro among the members is not expanded");
    const AstAttr *a = custom_attr(j->c, d);
    if (a) return refuse(j, a->loc, "a macro or an unknown attribute on the type may add members");
    /* Struct equality and hashing borrow the operands and their stored
     * properties. Enum comparison also builds a pair of the values. */
    const bool borrows = d->kind == DECL_STRUCT && (proto == P_EQ || proto == P_HASH);
    if (t->no_copy && !borrows && !(proto == P_HASH && by_hand)) return refuse(j, d->loc, "the type cannot be copied");
    if (!j->collected) collect(j->x, j->c, t, &j->subject);
    j->collected = true;
    bool by_shape = d->kind != DECL_ENUM && !by_hand && (proto == P_EQ || proto == P_HASH || proto == P_EN || proto == P_DE);
    if (by_shape && j->subject.problem) return refuse(j, j->subject.problem_loc, j->subject.problem);
    return true;
}

static bool name_is_foreign(Index *x, Scope *at, const char *name) {
    AstType t = { .kind = TYPE_NAMED };
    t.as.named.name.name = sv_from_cstr(name);
    return resolve(x, at, &t, 0).kind == REF_FOREIGN;
}

static bool stdlib_names_free(Job *j, Scope *where, uint32_t proto) {
    static const char *const k_eq_struct[] = { "Bool", NULL };
    static const char *const k_eq_enum[] = { "Bool", "Int", NULL };
    static const char *const k_hash[] = { "Hasher", "Int", NULL };
    static const char *const k_cmp[] = { "Bool", "Int", NULL };
    static const char *const k_key[] = { "String", "Int", NULL };
    static const char *const k_en_struct[] = { "Encoder", NULL };
    static const char *const k_en_enum[] = { "Encoder", "EncodingError", NULL };
    static const char *const k_de_struct[] = { "Decoder", NULL };
    static const char *const k_de_enum[] = { "Decoder", "ArraySlice", "DecodingError", NULL };
    const bool is_enum = j->t->decl->kind == DECL_ENUM;
    const char *const *names = NULL;
    switch (proto) {
        case P_EQ: names = is_enum ? k_eq_enum : k_eq_struct; break;
        case P_HASH: names = k_hash; break;
        case P_CMP: names = k_cmp; break;
        case P_KEY: names = k_key; break;
        case P_EN: names = is_enum ? k_en_enum : k_en_struct; break;
        case P_DE: names = is_enum ? k_de_enum : k_de_struct; break;
        default: return true;
    }
    for (uint32_t i = 0; names[i]; i++) {
        if (!name_is_foreign(j->x, where, names[i])) return false;
        if (proto == P_DE && where != j->t->own && !name_is_foreign(j->x, j->t->own, names[i])) return false;
    }
    if ((proto == P_EN || proto == P_DE) && !name_is_foreign(j->x, j->t->own, "CodingKey")) return false;
    return true;
}

/* Derived code qualifies standard-library types with `Swift.`; if a type hides `Swift` in scope, fall back to
 * unqualified names when every stdlib name this derivation emits is unshadowed. */
static bool check_names(Job *j, uint32_t proto, bool *qualify_swift) {
    *qualify_swift = true;
    if (proto == P_ITER || proto == P_RAW) return true;
    Scope *where = j->t->stated[proto].where;
    if (name_is_foreign(j->x, where, "Swift") &&
        ((proto != P_EN && proto != P_DE) || name_is_foreign(j->x, j->t->own, "Swift"))) return true;
    *qualify_swift = false;
    if (stdlib_names_free(j, where, proto)) return true;
    return refuse(j, j->t->decl->loc, "a type of the module hides one that derived code needs");
}

static void strip_swift_type(AstType *t) {
    while (t) {
        if (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        else if (t->kind == TYPE_EXISTENTIAL || t->kind == TYPE_OPTIONAL) t = t->as.unary.inner;
        else break;
    }
    if (!t || t->kind != TYPE_NAMED || !t->as.named.base) return;
    const AstType *b = t->as.named.base;
    if (b->kind == TYPE_NAMED && !b->as.named.base && b->as.named.generic_arg_count == 0 &&
        sv_eq_cstr(b->as.named.name.name, "Swift")) {
        t->as.named.base = NULL;
    }
}

static bool is_synth_swift_expr(StrView name) {
    return sv_eq_cstr(name, "EncodingError") || sv_eq_cstr(name, "DecodingError") || sv_eq_cstr(name, "ArraySlice");
}

static void strip_swift_expr(AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_MEMBER: {
            AstExpr *b = e->as.member.base;
            if (b && b->kind == EXPR_IDENT && sv_eq_cstr(b->as.ident.name, "Swift") &&
                is_synth_swift_expr(e->as.member.member.name)) {
                AstIdent id = e->as.member.member;
                e->kind = EXPR_IDENT;
                e->as.ident = id;
                return;
            }
            strip_swift_expr(b);
            break;
        }
        case EXPR_CALL:
            strip_swift_expr(e->as.call.callee);
            for (uint32_t i = 0; i < e->as.call.arg_count; i++) strip_swift_expr(e->as.call.args[i].value);
            break;
        case EXPR_TRY: strip_swift_expr(e->as.try_expr.expr); break;
        default: break;
    }
}

static void strip_swift_stmt(AstStmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_DECL: {
            AstDecl *d = s->as.decl;
            if (d && (d->kind == DECL_VAR || d->kind == DECL_LET)) {
                for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                    strip_swift_type(d->as.var_decl.bindings[i].type);
                    strip_swift_expr(d->as.var_decl.bindings[i].init);
                }
            }
            break;
        }
        case STMT_EXPR:
        case STMT_THROW:
            strip_swift_expr(s->as.expr);
            break;
        case STMT_SWITCH:
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                const AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
                for (uint32_t k = 0; k < sc->stmt_count; k++) strip_swift_stmt(sc->stmts[k]);
            }
            break;
        case STMT_GUARD:
        case STMT_IF:
            for (uint32_t i = 0; i < s->as.if_stmt.else_count; i++) strip_swift_stmt(s->as.if_stmt.else_body[i]);
            break;
        default: break;
    }
}

static void strip_swift_derived(ConfDerived *d) {
    for (uint32_t i = 0; i < d->member_count; i++) {
        AstDecl *m = d->members[i];
        if (!d->requirements[i] && m->kind == DECL_ENUM) {
            for (uint32_t k = 0; k < m->as.type_decl.inherit_count; k++) {
                strip_swift_type(m->as.type_decl.inherits[k]);
            }
        } else if (m->kind == DECL_FUNC || m->kind == DECL_INIT) {
            strip_swift_type(m->as.func_decl.ret_type);
            for (uint32_t k = 0; k < m->as.func_decl.param_count; k++) {
                strip_swift_type(m->as.func_decl.params[k].type);
            }
            for (uint32_t k = 0; k < m->as.func_decl.body_count; k++) {
                strip_swift_stmt(m->as.func_decl.body[k]);
            }
        } else if (m->kind == DECL_VAR || m->kind == DECL_LET) {
            for (uint32_t k = 0; k < m->as.var_decl.binding_count; k++) {
                strip_swift_type(m->as.var_decl.bindings[k].type);
            }
        }
    }
}

static void put_attr(DsCtx *c, AstAttrList *list, AstAttr attr) {
    AstAttr *items = ARENA_ALLOC_N(c->arena, AstAttr, list->count + 1);
    if (list->count > 0) memcpy(items, list->items, sizeof(*items) * list->count);
    items[list->count++] = attr;
    list->items = items;
}

static void belong_to(DsCtx *c, const AstAttr *actor, ConfDerived *d) {
    for (uint32_t i = 0; i < d->member_count; i++) {
        if (!d->requirements[i]) continue;
        d->members[i]->mods &= ~MOD_NONISOLATED;
        put_attr(c, &d->members[i]->attrs, *actor);
    }
}

/* Can other modules name the type, in source or in code that they inline? */
static bool is_exported(const Type *t) {
    for (const Scope *s = t->own; s; s = s->up) {
        const AstDecl *d = s->decl && s->decl->kind == DECL_EXTENSION && s->type ? s->type->decl : s->decl;
        if (!d) return false;
        bool usable = (d->mods & (MOD_PUBLIC | MOD_OPEN)) != 0;
        const Scope *up = d == s->decl ? s->up : s->type->own->up;
        if (!usable && up && up->decl && up->decl->kind == DECL_EXTENSION) usable = (up->decl->mods & MOD_PUBLIC) != 0;
        for (uint32_t i = 0; i < d->attrs.count; i++) usable |= same_name(bare_attr_name(&d->attrs.items[i]), "usableFromInline");
        if (!usable) return false;
        if (s->decl != d) s = s->type->own;     /* go on with what surrounds the extended type */
    }
    return true;
}

/* Other modules may see into `init(rawValue:)` and `rawValue` of a public enum. */
static void mark_inlinable(DsCtx *c, const Type *t, ConfDerived *d) {
    bool exported = is_exported(t);
    for (uint32_t i = 0; i < d->member_count; i++) {
        AstDecl *m = d->members[i];
        AstAttr attr = { .name = sv_from_cstr("@inlinable"), .loc = m->loc };
        if (exported && m->kind == DECL_INIT) put_attr(c, &m->attrs, attr);
        if (exported && m->kind == DECL_VAR) put_attr(c, &m->as.var_decl.bindings[0].accessors[0].attrs, attr);
        if (!exported && m->kind == DECL_TYPEALIAS && (m->mods & MOD_PUBLIC)) m->mods = (m->mods & ~MOD_PUBLIC) | MOD_INTERNAL;
    }
}

/* Does this protocol of the module follow from the item? What the files do not declare cannot lead to it. */
static ConfAnswer item_leads_to(Index *x, Scope *at, const AstType *item, const Type *proto) {
    item = strip(item);
    if (!item || item->kind == TYPE_SUPPRESSED || item->kind == TYPE_ANY) return CONF_NO;
    Ref r = resolve(x, at, item, 0);
    ConfAnswer all = CONF_NO;
    if (r.kind == REF_SHAPE && r.written->kind == TYPE_COMPOSITION && !is_circle(x, r.written)) {
        const Behind here = { r.written, x->behind };
        x->behind = &here;
        for (uint32_t i = 0; i < r.written->as.comp.type_count && all != CONF_YES; i++) {
            const ConfAnswer a = item_leads_to(x, r.at, r.written->as.comp.types[i], proto);
            if (a != CONF_NO) all = a;
        }
        x->behind = here.up;
        return all;
    }
    if (r.kind == REF_FOREIGN) return CONF_NO;
    if (r.kind != REF_TYPE) return CONF_UNKNOWN;
    if (r.type == proto) return CONF_YES;
    if (r.type->decl->kind != DECL_PROTOCOL || r.type->mark == x->mark) return CONF_NO;
    r.type->mark = x->mark;
    const AstDecl *d = r.type->decl;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count + d->as.type_decl.where_clause.req_count; i++) {
        const uint32_t k = i - d->as.type_decl.inherit_count;
        const bool inherited = i < d->as.type_decl.inherit_count;
        if (!inherited && !is_about_self(&d->as.type_decl.where_clause.reqs[k])) continue;
        const AstType *next = inherited ? d->as.type_decl.inherits[i] : d->as.type_decl.where_clause.reqs[k].rhs;
        const ConfAnswer a = item_leads_to(x, inherited ? clause_of(x, r.type->own) : r.type->own, next, proto);
        if (a == CONF_YES) return a;
        if (a == CONF_UNKNOWN) all = a;
    }
    return all;
}

/* Does `t` (whose conformance stands at `where`) meet this constraint of a generic parameter? */
static ConfAnswer meets_constraint(Index *x, Type *t, const Scope *where, Scope *at, const AstType *constraint) {
    constraint = strip(constraint);
    if (!constraint) return CONF_YES;
    if (x->outside && x->outside->satisfies) {
        const ConfPlace place = { known_place(x, at), NULL, at ? at->file : x->file, false };
        const ConfAnswer ans = x->outside->satisfies(x->outside->ctx, t->decl, where->decl, &place, constraint);
        if (ans != CONF_UNKNOWN) return ans;
    }
    const Ref r = resolve(x, at, constraint, 0);
    if (r.kind == REF_SHAPE && r.written->kind == TYPE_COMPOSITION && !is_circle(x, r.written)) {
        const Behind here = { r.written, x->behind };
        ConfAnswer res = CONF_YES;
        x->behind = &here;
        for (uint32_t i = 0; i < r.written->as.comp.type_count; i++) {
            const ConfAnswer one = meets_constraint(x, t, where, r.at, r.written->as.comp.types[i]);
            if (one == CONF_NO) { res = CONF_NO; break; }
            if (one == CONF_UNKNOWN) res = CONF_UNKNOWN;
        }
        x->behind = here.up;
        return res;
    }
    if (r.kind == REF_FOREIGN) {
        const uint32_t implies = ask_name(x, &r).implies;
        for (uint32_t p = 0; p < P_COUNT; p++) {
            const Query q = { x, t->own, p };
            const Ref self = { .kind = REF_TYPE, .type = t, .at = t->own };
            if ((implies & BIT(p)) && nominal_conforms(&q, &self, 0) == CONF_NO) return CONF_NO;
        }
        return CONF_UNKNOWN;
    }
    if (r.kind != REF_TYPE) return CONF_UNKNOWN;
    if (r.type->decl->kind != DECL_PROTOCOL) return CONF_NO;
    ConfAnswer best = CONF_NO;
    x->mark++;
    for (uint32_t i = 0; i <= t->extensions.count; i++) {
        Scope *ext = i ? (Scope *)t->extensions.items[i - 1] : t->own;
        for (uint32_t k = 0; k < ext->decl->as.type_decl.inherit_count; k++) {
            const ConfAnswer a = item_leads_to(x, clause_of(x, ext), ext->decl->as.type_decl.inherits[k], r.type);
            if (a == CONF_YES && !has_conditions(ext)) return CONF_YES;
            if (a != CONF_NO) best = CONF_UNKNOWN;
        }
    }
    return t->unclear && best == CONF_NO ? CONF_UNKNOWN : best;
}

static ConfAnswer param_meets_local_proto(Index *x, const Scope *where, const AstType *param, const Type *proto) {
    ConfAnswer best = CONF_NO;
    for (const Scope *s = where; s; s = (s->decl && s->decl->kind == DECL_EXTENSION && s->type) ? s->type->own : s->up) {
        const AstDecl *d = s->decl;
        if (!d) continue;
        const AstGenericClause *g = is_type_decl(d) ? &d->as.type_decl.generics : NULL;
        const AstWhereClause *w = (is_type_decl(d) || d->kind == DECL_EXTENSION) ? &d->as.type_decl.where_clause : NULL;
        for (uint32_t i = 0; g && i < g->param_count; i++) {
            if (!param->as.named.base && sv_eq(g->params[i].name.name, param->as.named.name.name) && g->params[i].constraint) {
                x->mark++;
                const ConfAnswer a = item_leads_to(x, (Scope *)s, g->params[i].constraint, proto);
                if (a == CONF_YES) return CONF_YES;
                if (a == CONF_UNKNOWN) best = CONF_UNKNOWN;
            }
        }
        for (uint32_t i = 0; w && i < w->req_count; i++) {
            const AstGenericReq *r = &w->reqs[i];
            if (r->kind != REQ_CONFORM || !same_path(r->lhs, param)) continue;
            x->mark++;
            const ConfAnswer a = item_leads_to(x, (Scope *)s, r->rhs, proto);
            if (a == CONF_YES) return CONF_YES;
            if (a == CONF_UNKNOWN) best = CONF_UNKNOWN;
        }
    }
    return best;
}

/* Does `param` satisfy `constraint` under the generic requirements that hold at `where`? */
static ConfAnswer param_satisfies_type(Index *x, const Scope *where, Scope *constraint_scope,
                                       const AstType *param, const AstType *constraint) {
    constraint = strip(constraint);
    if (!constraint || constraint->kind == TYPE_SUPPRESSED || constraint->kind == TYPE_ANY) return CONF_YES;
    const Ref r = resolve(x, constraint_scope, constraint, 0);
    if (r.kind == REF_SHAPE && (r.written->kind == TYPE_SUPPRESSED || r.written->kind == TYPE_ANY)) return CONF_YES;
    if (r.kind == REF_SHAPE && r.written->kind == TYPE_COMPOSITION && !is_circle(x, r.written)) {
        const Behind here = { r.written, x->behind };
        ConfAnswer res = CONF_YES;
        x->behind = &here;
        for (uint32_t i = 0; i < r.written->as.comp.type_count; i++) {
            const ConfAnswer one = param_satisfies_type(x, where, r.at, param, r.written->as.comp.types[i]);
            if (one == CONF_NO) { res = CONF_NO; break; }
            if (one == CONF_UNKNOWN) res = CONF_UNKNOWN;
        }
        x->behind = here.up;
        return res;
    }
    if (r.kind == REF_TYPE) {
        if (r.type->decl->kind != DECL_PROTOCOL) return CONF_UNKNOWN;
        return param_meets_local_proto(x, where, param, r.type);
    }
    if (r.kind == REF_FOREIGN) {
        const uint32_t said = ask_name(x, &r).says;
        if (said != 0) {
            ConfAnswer res = CONF_YES;
            for (uint32_t p = 0; p < P_COUNT; p++) {
                if (!(said & BIT(p))) continue;
                const Query q = { x, (Scope *)where, p };
                const ConfAnswer one = param_conforms(&q, param, 0);
                if (one == CONF_NO) return CONF_NO;
                if (one == CONF_UNKNOWN) res = CONF_UNKNOWN;
            }
            return res;
        }
    }
    return CONF_UNKNOWN;
}

/* Does every condition of `member_in` hold wherever `conf_where`'s conditions hold? */
static ConfAnswer conditions_cover(Index *x, const Scope *member_in, const Scope *conf_where) {
    if (!member_in || !conf_where) return CONF_UNKNOWN;
    if (member_in == conf_where) return CONF_YES;
    if (gives_arguments(member_in) && !has_conditions(conf_where)) return CONF_NO;
    if (!has_conditions(member_in) || gives_arguments(member_in)) return CONF_UNKNOWN;
    const AstWhereClause *w = &member_in->decl->as.type_decl.where_clause;
    if (w->req_count == 0) return CONF_UNKNOWN;
    ConfAnswer res = CONF_YES;
    for (uint32_t i = 0; i < w->req_count; i++) {
        const AstGenericReq *r = &w->reqs[i];
        const AstType *lhs = strip(r->lhs);
        if (r->kind != REQ_CONFORM || !lhs || lhs->kind != TYPE_NAMED || lhs->as.named.base ||
            lhs->as.named.generic_arg_count > 0) {
            const AstWhereClause *cw = (conf_where->decl &&
                                        (conf_where->decl->kind == DECL_EXTENSION || is_type_decl(conf_where->decl)))
                                           ? &conf_where->decl->as.type_decl.where_clause
                                           : NULL;
            bool exact = false;
            if (cw && member_in->type && member_in->type == conf_where->type && member_in->up == conf_where->up) {
                for (uint32_t k = 0; !exact && k < cw->req_count; k++) {
                    const AstGenericReq *sr = &cw->reqs[k];
                    if (sr->kind != r->kind || !same_path(sr->lhs, r->lhs) || !same_path(sr->rhs, r->rhs)) continue;
                    const Ref ra = resolve(x, (Scope *)conf_where, sr->rhs, 0);
                    const Ref rb = resolve(x, (Scope *)member_in, r->rhs, 0);
                    exact = (ra.kind == REF_TYPE && rb.kind == REF_TYPE && ra.type == rb.type) ||
                            (ra.kind == REF_FOREIGN && rb.kind == REF_FOREIGN);
                }
            }
            if (!exact) res = CONF_UNKNOWN;
            continue;
        }
        const ConfAnswer a = param_satisfies_type(x, conf_where, (Scope *)member_in, lhs, r->rhs);
        if (a == CONF_YES) continue;
        if (a == CONF_UNKNOWN) { res = CONF_UNKNOWN; continue; }
        /* CONF_NO is decisive only if no same-type, class, or unknown constraint on `lhs` holds at `conf_where`. */
        bool may_be_hidden = false;
        for (const Scope *s = conf_where; !may_be_hidden && s;
             s = (s->decl && s->decl->kind == DECL_EXTENSION && s->type) ? s->type->own : s->up) {
            const AstDecl *sd = s->decl;
            if (!sd) continue;
            const AstGenericClause *sg = is_type_decl(sd) ? &sd->as.type_decl.generics : NULL;
            const AstWhereClause *sw = (is_type_decl(sd) || sd->kind == DECL_EXTENSION) ? &sd->as.type_decl.where_clause : NULL;
            for (uint32_t k = 0; sg && !may_be_hidden && k < sg->param_count; k++) {
                if (!sv_eq(sg->params[k].name.name, lhs->as.named.name.name) || !sg->params[k].constraint) continue;
                const Ref cr = resolve(x, (Scope *)s, sg->params[k].constraint, 0);
                if (cr.kind == REF_TYPE) may_be_hidden = cr.type->decl->kind != DECL_PROTOCOL;
                else if (cr.kind == REF_FOREIGN) may_be_hidden = ask_is_class(x, &cr) != CONF_NO;
                else may_be_hidden = true;
            }
            for (uint32_t k = 0; sw && !may_be_hidden && k < sw->req_count; k++) {
                const AstGenericReq *sr = &sw->reqs[k];
                if (sr->kind == REQ_SAME_TYPE) {
                    if (same_path(sr->lhs, lhs) || same_path(sr->rhs, lhs)) may_be_hidden = true;
                    continue;
                }
                if (sr->kind != REQ_CONFORM || !same_path(sr->lhs, lhs)) continue;
                const Ref cr = resolve(x, (Scope *)s, sr->rhs, 0);
                if (cr.kind == REF_TYPE) may_be_hidden = cr.type->decl->kind != DECL_PROTOCOL;
                else if (cr.kind == REF_FOREIGN) may_be_hidden = ask_is_class(x, &cr) != CONF_NO;
                else may_be_hidden = true;
            }
        }
        if (!may_be_hidden) return CONF_NO;
        res = CONF_UNKNOWN;
    }
    return res;
}

static bool param_is_operand(const OpenOperator *o, StrView name) {
    if ((o->param[0] && sv_eq(o->param[0]->as.named.name.name, name)) ||
        (o->param[1] && sv_eq(o->param[1]->as.named.name.name, name))) return true;
    for (uint32_t i = 0; i < o->arg_map_count; i++) {
        if (sv_eq(o->arg_maps[i].op_param->as.named.name.name, name)) return true;
    }
    return false;
}

static const OpenArgMap *find_arg_map(const OpenOperator *o, StrView op_param_name) {
    for (uint32_t i = 0; i < o->arg_map_count; i++) {
        if (sv_eq(o->arg_maps[i].op_param->as.named.name.name, op_param_name)) return &o->arg_maps[i];
    }
    return NULL;
}

static bool same_operand_param(const OpenOperator *o) {
    return o->param[0] && o->param[1] &&
           sv_eq(o->param[0]->as.named.name.name, o->param[1]->as.named.name.name);
}

/* A comparison witness takes (Self, Self). Identical projections of the two
 * operands therefore agree without any assumptions about their concrete type. */
static bool same_operand_projection(const OpenOperator *o, const AstType *a, const AstType *b) {
    if (!o->param[0] || !o->param[1]) return false;
    if (!a || !b || same_operand_param(o)) return false;
    for (a = strip(a), b = strip(b); a && b; a = strip(a->as.named.base), b = strip(b->as.named.base)) {
        if (a->kind != TYPE_NAMED || b->kind != TYPE_NAMED ||
            a->as.named.generic_arg_count || b->as.named.generic_arg_count) return false;
        if (!a->as.named.base || !b->as.named.base)
            return (same_path(a, o->param[0]) && same_path(b, o->param[1])) ||
                   (same_path(a, o->param[1]) && same_path(b, o->param[0]));
        if (!sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
    }
    return false;
}

/* Does `o` compare values of `t`? CONF_YES: definitely matches, CONF_NO: cannot match, CONF_UNKNOWN: unsure. */
static ConfAnswer open_matches(Index *x, Type *t, const Scope *where, const OpenOperator *o) {
    const AstDecl *f = o->op->decl;
    if ((f->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) && o->op->file != where->file) return CONF_NO;
    if (o->only_type && o->only_type != t) return CONF_NO;
    if (o->op->in_if) return CONF_UNKNOWN;
    ConfAnswer res = (o->has_unknown || o->ret_is_param) ? CONF_UNKNOWN : CONF_YES;
    if (o->only_type && !o->param[0] && !o->param[1] && !o->arg_map_count) res = CONF_UNKNOWN;
    for (uint32_t k = 0; k < f->as.func_decl.generics.param_count; k++) {
        const AstGenericParam *p = &f->as.func_decl.generics.params[k];
        if (!param_is_operand(o, p->name.name)) { res = CONF_UNKNOWN; continue; }
        if (!p->constraint) continue;
        const OpenArgMap *m = find_arg_map(o, p->name.name);
        const ConfAnswer a = m ? param_satisfies_type(x, where, o->op, m->type_param, p->constraint)
                               : meets_constraint(x, t, where, o->op, p->constraint);
        if (a == CONF_NO) return CONF_NO;
        if (a == CONF_UNKNOWN) res = CONF_UNKNOWN;
    }
    for (uint32_t k = 0; k < f->as.func_decl.where_clause.req_count; k++) {
        const AstGenericReq *r = &f->as.func_decl.where_clause.reqs[k];
        if (r->kind == REQ_SAME_TYPE && same_operand_projection(o, r->lhs, r->rhs)) continue;
        if (r->kind != REQ_CONFORM) { res = CONF_UNKNOWN; continue; }
        const bool on_op = (o->param[0] && same_path(r->lhs, o->param[0])) ||
                           (o->param[1] && same_path(r->lhs, o->param[1]));
        const AstType *lhs = strip(r->lhs);
        const OpenArgMap *m = (!on_op && lhs && lhs->kind == TYPE_NAMED && !lhs->as.named.base &&
                               lhs->as.named.generic_arg_count == 0)
                                  ? find_arg_map(o, lhs->as.named.name.name) : NULL;
        if (!on_op && !m) { res = CONF_UNKNOWN; continue; }
        const ConfAnswer a = m ? param_satisfies_type(x, where, o->op, m->type_param, r->rhs)
                               : meets_constraint(x, t, where, o->op, r->rhs);
        if (a == CONF_NO) return CONF_NO;
        if (a == CONF_UNKNOWN) res = CONF_UNKNOWN;
    }
    return res;
}

/* Count direct protocol constraints on the operand parameters of `o`, and capture the single local protocol if there is one. */
static uint32_t count_op_constraints(Index *x, const OpenOperator *o, Type **single_proto) {
    const AstDecl *f = o->op->decl;
    uint32_t n = 0;
    *single_proto = NULL;
    for (uint32_t k = 0; k < f->as.func_decl.generics.param_count; k++) {
        const AstGenericParam *p = &f->as.func_decl.generics.params[k];
        if (!p->constraint || !param_is_operand(o, p->name.name)) continue;
        n++;
        Ref r = resolve(x, o->op, p->constraint, 0);
        if (r.kind == REF_TYPE && r.type->decl->kind == DECL_PROTOCOL &&
            (n == 1 || *single_proto == r.type)) *single_proto = r.type;
        else *single_proto = NULL;
    }
    for (uint32_t k = 0; k < f->as.func_decl.where_clause.req_count; k++) {
        const AstGenericReq *r = &f->as.func_decl.where_clause.reqs[k];
        if (r->kind != REQ_CONFORM) continue;
        if ((o->param[0] && same_path(r->lhs, o->param[0])) || (o->param[1] && same_path(r->lhs, o->param[1]))) {
            n++;
            Ref rr = resolve(x, o->op, r->rhs, 0);
            if (rr.kind == REF_TYPE && rr.type->decl->kind == DECL_PROTOCOL &&
                (n == 1 || *single_proto == rr.type)) *single_proto = rr.type;
            else *single_proto = NULL;
        }
    }
    return n;
}

/* 1: `a` strictly beats `b`, -1: `b` strictly beats `a`, 0: definitely incomparable (ambiguous), 2: cannot tell. */
static int compare_open_ops(Index *x, const OpenOperator *a, const OpenOperator *b) {
    Type *pa = NULL, *pb = NULL;
    const uint32_t na = count_op_constraints(x, a, &pa), nb = count_op_constraints(x, b, &pb);
    const bool same_a = same_operand_param(a), same_b = same_operand_param(b);
    if (!a->only_type != !b->only_type) return a->only_type ? 1 : -1;
    if (na == 0 && nb == 0) {
        if (same_a != same_b) return same_a ? 1 : -1;
        return 0;
    }
    if (na > 0 && nb == 0 && (same_a || !same_b)) return 1;
    if (nb > 0 && na == 0 && (same_b || !same_a)) return -1;
    /* With the same protocol bounds the one-parameter form is more specific. */
    if (same_a != same_b && pa && pa == pb && a->param[0] && a->param[1] && b->param[0] && b->param[1])
        return same_a ? 1 : -1;
    if (na == 1 && nb == 1 && pa && pb && same_a && same_b) {
        if (pa == pb) return 0;
        /* Check direct protocol refinement between pa and pb. */
        bool pa_ref_pb = false, pb_ref_pa = false;
        x->mark++;
        for (uint32_t i = 0; i < pa->decl->as.type_decl.inherit_count; i++) {
            if (item_leads_to(x, clause_of(x, pa->own), pa->decl->as.type_decl.inherits[i], pb) == CONF_YES) pa_ref_pb = true;
        }
        x->mark++;
        for (uint32_t i = 0; i < pb->decl->as.type_decl.inherit_count; i++) {
            if (item_leads_to(x, clause_of(x, pb->own), pb->decl->as.type_decl.inherits[i], pa) == CONF_YES) pb_ref_pa = true;
        }
        if (pa_ref_pb != pb_ref_pa) return pa_ref_pb ? 1 : -1;
        return 0;
    }
    return 2;
}

typedef enum { OPEN_NONE = 0, OPEN_SATISFIED, OPEN_UNKNOWN } OpenStatus;

/* Do generic top-level operators in the module satisfy or block derivation of `requirement` for `t`? */
static OpenStatus check_open_operators(Index *x, Type *t, const Scope *where, uint32_t requirement) {
    const OpenOperator **matched = NULL;
    uint32_t matched_count = 0, unknown_count = 0;
    for (uint32_t i = 0; i < x->open.count; i++) {
        const OpenOperator *o = (const OpenOperator *)x->open.items[i];
        if (o->requirement != requirement) continue;
        const ConfAnswer a = open_matches(x, t, where, o);
        if (a == CONF_NO) continue;
        if (a == CONF_UNKNOWN) { unknown_count++; continue; }
        if (!matched) matched = ARENA_ALLOC_N(x->arena, const OpenOperator *, x->open.count);
        matched[matched_count++] = o;
    }
    if (matched_count == 0 && unknown_count == 0) return OPEN_NONE;
    if (!x->outside || !x->outside->satisfies) return OPEN_UNKNOWN;
    if (unknown_count > 0) return OPEN_UNKNOWN;
    if (matched_count == 1) return OPEN_SATISFIED;
    /* Multiple generic operators match: if one is strictly best it witnesses the requirement; if ambiguous, Swift derives. */
    bool unsure = false;
    for (uint32_t i = 0; i < matched_count; i++) {
        bool best = true;
        for (uint32_t k = 0; k < matched_count && best; k++) {
            if (k == i) continue;
            const int cmp = compare_open_ops(x, matched[i], matched[k]);
            if (cmp == 2) unsure = true;
            if (cmp != 1) best = false;
        }
        if (best) return OPEN_SATISFIED;
    }
    return unsure ? OPEN_UNKNOWN : OPEN_NONE;
}

static bool derive_one(Job *j, uint32_t proto, uint32_t start) {
    Type *t = j->t;
    const Stated *s = &t->stated[proto];
    const Scope *conf_where = s->where ? s->where : t->own;
    uint32_t needs = k_needs[proto], met = 0, maybe = 0;
    /* Without a raw type, RawValue is inferred from rawValue rather than synthesized. */
    if (proto == P_RAW && !find_raw_type(j->x, t, &(Ref){0})) needs &= ~BIT(R_RAW_TYPE);
    /* A member that only `extension G<Int>` has does not serve all of G. */
    for (uint32_t r = 0; r < R_COUNT; r++) {
        if (!(needs & BIT(r))) continue;
        if (met_by_hand(t, r, conf_where, j->defaults)) met |= BIT(r);
        else if (t->only_in[r]) {
            const ConfAnswer cov = conditions_cover(j->x, t->only_in[r], conf_where);
            if (cov == CONF_YES) met |= BIT(r);
            else if (cov == CONF_UNKNOWN || ((t->maybe | j->maybe_defaults) & BIT(r))) maybe |= BIT(r);
        } else if ((t->maybe | j->maybe_defaults) & BIT(r)) maybe |= BIT(r);
    }
    if (met == needs) return true;
    const bool hashes_by_hand = proto == P_HASH && (met & BIT(R_HASH_INTO));
    const bool has_hash_value = proto == P_HASH && (met & BIT(R_HASH_VALUE));
    const bool custom_hash = hashes_by_hand || has_hash_value;
    if (proto == P_HASH && !can_derive(t->decl, P_EQ) && !custom_hash) return true;
    if (!s->where) {
        if (!(t->stated_unknown & BIT(proto))) return true;
        return refuse(j, t->unknown_item->loc, "what a protocol of the type inherits from is not known");
    }
    /* `class B: A, P` where A conforms and P leads to the same protocol: the conformance is inherited. */
    if (s->implied && t->decl->kind == DECL_CLASS && superclass_has(j->x, t, proto) == CONF_YES) return true;
    uint32_t supplied;
    if (!library_supplies(j, proto, custom_hash, &supplied)) return false;
    if ((met | supplied) == needs) return true;
    if (maybe) return refuse(j, t->decl->loc, "whether a member is written by hand is not certain");
    if (proto == P_EQ || proto == P_CMP) {
        const OpenStatus os = check_open_operators(j->x, t, s->where, proto == P_EQ ? R_EQ : R_LESS);
        if (os == OPEN_SATISFIED) return true;
        if (os == OPEN_UNKNOWN) return refuse(j, t->decl->loc, "a generic operator in the module may compare the values");
    }
    if (s->implied && has_conditions(s->where)) {
        return refuse(j, s->where->decl->loc, "a conformance with conditions does not imply another one");
    }
    if (proto == P_CMP && find_raw_type(j->x, t, &(Ref){0})) {
        return refuse(j, t->decl->loc, "an enum with a raw type has no derived order");
    }
    if (proto == P_RAW) {
        Ref alias = {0}, raw = {0};
        if (find_raw_value_alias(j->x, t, &alias) && find_raw_type(j->x, t, &raw) &&
            ask_same(j->x, &alias, &raw) == CONF_NO) {
            return refuse(j, t->decl->loc, "a declared RawValue does not match the raw type of the enum");
        }
    }
    for (uint32_t i = 0; s->where != t->own && i < s->where->decl->attrs.count; i++) {
        const AstAttr *a = &s->where->decl->attrs.items[i];
        if (is_plain_attr(j->c, a) && !conf_is_global_actor(j->c, a)) continue;
        return refuse(j, s->where->decl->loc, "the extension belongs to a global actor or has a macro");
    }
    if (s->actor && proto != P_EQ && proto != P_HASH && proto != P_CMP) {
        return refuse(j, s->actor->loc, "a conformance belongs to a global actor");
    }
    bool qualify_swift = true;
    if (!check_type(j, proto, custom_hash) || !check_names(j, proto, &qualify_swift)) return false;
    ConfDerived d = { .type = t->decl, .where = s->where->decl, .proto = conf_protocol_names[proto], .implied = s->implied,
                      .hashes_by_hand = hashes_by_hand, .has_hash_value = has_hash_value };
    uint32_t refusals = j->c->refusal_count;
    if (!k_derive[proto](j->c, j->facts, &j->subject.s, &d)) {
        if (j->c->refusal_count == refusals) refuse(j, t->decl->loc, "the members cannot be derived");
        return false;
    }
    if (!qualify_swift) strip_swift_derived(&d);
    drop_written(j, &d, start, met);
    if (s->actor) belong_to(j->c, s->actor, &d);
    if (proto == P_RAW) mark_inlinable(j->c, t, &d);
    if (d.member_count > 0) push_derived(j, &d);
    return true;
}

static bool synthesize_type(Job *j, Type *t);

/* A derived `CodingKeys` is a type of its own, whose members are derived like those of a written one. */
static bool synthesize_helpers(Job *j, uint32_t start) {
    uint32_t end = j->out->count;
    for (uint32_t i = start; i < end; i++) {
        for (uint32_t k = 0; k < j->out->items[i].member_count; k++) {
            AstDecl *m = j->out->items[i].members[k];
            if (j->out->items[i].requirements[k] || m->kind != DECL_ENUM) continue;
            const AstDecl *home = j->out->items[i].homes[k];
            Type *t = ARENA_ALLOC(j->c->arena, Type);
            t->decl = m;
            t->own = new_scope(j->x, scope_of(j->x, home ? home : j->out->items[i].where), m);
            t->own->file = j->t->own->file;
            t->own->in_if = false;
            t->own->type = t;
            put_scope(j->x, m, t->own);
            Job inner = { .x = j->x, .c = j->c, .facts = j->facts, .out = j->out };
            if (!synthesize_type(&inner, t)) return false;
        }
    }
    return true;
}

static bool synthesize_type(Job *j, Type *t) {
    j->t = t;
    j->x->file = t->own->file;
    find_stated(j->x, t);
    scan(j->x, t);
    clause_defaults(j->x, t, &j->defaults, &j->maybe_defaults);
    uint32_t start = j->out->count;
    bool ok = true;
    for (uint32_t p = 0; p < P_COUNT && ok; p++) {
        if (can_derive(t->decl, p)) ok = derive_one(j, p, start);
    }
    if (ok) ok = synthesize_helpers(j, start);
    if (!ok) j->out->count = start;
    return ok;
}

static void push_refused(DsCtx *c, ConfDerivedList *l, ConfRefused r) {
    if (l->refused_count == l->refused_cap) {
        uint32_t cap = l->refused_cap ? l->refused_cap * 2 : 16;
        ConfRefused *items = ARENA_ALLOC_N(c->arena, ConfRefused, cap);
        if (l->refused_count > 0) memcpy(items, l->refused, sizeof(*items) * l->refused_count);
        l->refused = items;
        l->refused_cap = cap;
    }
    l->refused[l->refused_count++] = r;
}

bool conf_synthesize(DsCtx *c, const ConfFacts *facts, SourceFile *const *files, uint32_t file_count,
                     ConfDerivedList *out) {
    if (!facts) facts = conf_facts_from_files(c->arena, files, file_count, NULL);
    Index *x = (Index *)facts->ctx;
    bool ok = true;
    for (uint32_t i = 0; i < x->types.count; i++) {
        Type *t = (Type *)x->types.items[i];
        if (t->decl->kind == DECL_PROTOCOL) continue;
        Job j = { .x = x, .c = c, .facts = facts, .out = out };
        const uint32_t first = c->refusal_count;
        if (synthesize_type(&j, t)) continue;
        ok = false;
        push_refused(c, out, (ConfRefused){ t->decl, t->own->file, first, c->refusal_count - first });
    }
    return ok;
}
