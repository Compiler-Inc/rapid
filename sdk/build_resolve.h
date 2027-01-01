/*
 * build_resolve.h: private to build_names.c, build_resolve.c and build_conform.c.
 *
 *   build_names.c     module visibility, name tables, lookup, extended types
 *   build_resolve.c   sdk_resolve, the walk over every tree, default implementations
 *   build_conform.c   superclasses and conformances
 *   build_signature.c signatures, attribute types, typealiases, generic requirements
 */
#ifndef SDK_BUILD_RESOLVE_H
#define SDK_BUILD_RESOLVE_H

#include "sdk_build.h"

/* Number to number, open addressing. Key 0 is not used. */
typedef struct NumMap { uint64_t *keys; uint32_t *values; uint32_t count, cap; } NumMap;
void num_put(NumMap *m, uint64_t key, uint32_t value);
bool num_get(const NumMap *m, uint64_t key, uint32_t *value);
void num_free(NumMap *m);

typedef struct IdList { uint32_t *items; uint32_t count, cap; } IdList;

typedef enum RefKind {
    REF_ERROR = 0,      /* `why` says what is wrong */
    REF_DECL,           /* `id` */
    REF_PARAM,          /* a generic parameter */
    REF_DEPENDENT,      /* a member of a type that is only known when it is used */
    REF_MODULE,         /* `id` */
    REF_BUILTIN,        /* the compiler's own module, or a type of it */
    REF_LOCAL,          /* declared in the same function body */
    REF_STRUCTURAL,     /* a tuple, function, metatype or composition */
} RefKind;

typedef struct Ref { RefKind kind; uint32_t id; const char *why; } Ref;

/* What a name can see besides the types that contain it, innermost first. */
typedef struct Scope {
    const struct Scope *up;
    const AstGenericClause *generics;
    AstStmt *const *stmts;          /* types declared in a body */
    uint32_t stmt_count;
    const AstDecl *local;           /* a type declared in a body */
} Scope;

typedef struct Ctx {
    SdkModuleId module;
    SdkDeclId parent;               /* the type or extension around the name */
    const Scope *scope;
} Ctx;

typedef struct Constraint { SdkDeclId decl; bool suppressed; } Constraint;
typedef struct ConstraintList { Constraint *items; uint32_t count, cap; } ConstraintList;

typedef struct Resolver {
    SdkBuild *b;
    SdkMap names;                   /* every name once */
    uint32_t name_count;
    uint32_t *decl_name;            /* of types only, else 0 */
    NumMap types;                   /* (owner, name) to the first type; the rest in next_type */
    uint32_t *next_type;
    NumMap top;                     /* name to the first top-level type; the rest in next_top */
    uint32_t *next_top;
    NumMap moved;                   /* (former module's name, name) to a type */
    SdkMap module_names, module_abi_names;
    SdkMap usrs;                    /* of types */
    uint32_t words;                 /* of one row in the two tables below */
    uint32_t *exported;             /* module by module: itself and all it re-exports */
    uint32_t *visible;              /* module by module: what its files see */
    uint32_t *first_ext, *last_ext, *next_ext;   /* extensions of a type */
    uint8_t *super_state;           /* 0 not known, 1 being computed, 2 known */
    IdList *supers;                 /* superclass and protocols, stated directly */
    uint8_t *alias_state;
    Ref *alias_refs;
    NumMap member_cache;            /* (type, name) to declaration, 0 when there is none */
    uint32_t *stamp, stamp_now;     /* per declaration, for walks that visit once */
    uint32_t busy;                  /* supers being computed: do not cache what is missing */
    IdList *closure;                /* protocols: all they inherit; NULL until known */
    NumMap inherits;                /* (protocol, protocol) */
    bool binding;                   /* extensions are not all known: no inherited members */
    SdkModuleId swift;
    SdkDeclId array, dictionary, optional, inline_array;
    uint32_t dependent, builtin;    /* names without a declaration, by design */
    uint32_t resolved, unresolved;
    SdkMap macros;                  /* names of macros */
    SdkMap c_names, c_protocols;    /* types and protocols of headers by C name */
    uint32_t generics_unknown;
} Resolver;

/* build_names.c */
void names_open(Resolver *r, SdkBuild *b);
void names_close(Resolver *r);
uint32_t names_intern(Resolver *r, StrView s);
void names_bind_extensions(Resolver *r);
bool decl_is_type(AstDeclKind k);
bool decl_is_nominal(AstDeclKind k);
bool module_exports(const Resolver *r, SdkModuleId m, SdkModuleId what);
SdkDeclId module_type(Resolver *r, const char *module, const char *name);
Ctx decl_ctx(const Resolver *r, SdkDeclId id);      /* for the names in its header */
Ref resolve_type(Resolver *r, const Ctx *c, const AstType *t, bool store);
Ref alias_target(Resolver *r, SdkDeclId alias);
SdkDeclId ref_nominal(Resolver *r, Ref ref);        /* through typealiases; SDK_NONE if not nominal */
const IdList *decl_supers(Resolver *r, SdkDeclId nominal);
void expand_constraint(Resolver *r, const Ctx *c, const AstType *t, bool suppressed, int depth, ConstraintList *out);
void constraint_push(ConstraintList *l, SdkDeclId decl, bool suppressed);
void inherit_ctx(Resolver *r, SdkDeclId by, Scope *scope, Ctx *out);  /* for an inheritance clause */

/* build_conform.c */
void conformances_build(Resolver *r);
bool protocol_inherits(const Resolver *r, SdkDeclId p, SdkDeclId q);
const IdList *protocol_closure(const Resolver *r, SdkDeclId p);       /* all it inherits, not itself */

/* The parser keeps the `@` in the name. */
static inline StrView attr_name(const AstAttr *a) {
    return a->name.len && *a->name.ptr == '@' ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name;
}

/* build_signature.c */
void signatures_build(Resolver *r);

#endif /* SDK_BUILD_RESOLVE_H */
