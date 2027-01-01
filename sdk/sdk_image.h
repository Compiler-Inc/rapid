/*
 * sdk_image.h: every public declaration of an SDK, as syntax trees, in one mapped file.
 *
 * Declarations have ids. The fixed-size records and indexes are read from the mapping, so
 * opening a file costs the same for one module or three hundred. The syntax tree of a
 * declaration is built on first use, with the same AstDecl nodes the parser makes, and is
 * then kept: an imported declaration can go wherever a declaration of the user's own source
 * can. Imported Objective-C and C declarations are stored as the Swift declarations that
 * importing them gives.
 *
 * Nothing is guessed. A fact the importer could not establish is absent, and every function
 * below says how absence looks. Tables are complete or the build of the image fails.
 *
 * An SdkImage is not thread-safe: give each thread its own (they share the mapping's pages).
 */
#ifndef SDK_IMAGE_H
#define SDK_IMAGE_H

#include "../compiler/ast.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SdkImage SdkImage;

/* Ids are dense, start at 1, and are only meaningful for the image they came from. */
typedef uint32_t SdkDeclId;
typedef uint32_t SdkModuleId;
#define SDK_NONE 0u

/* A list inside the mapping. Valid until the image is closed. */
typedef struct SdkIds {
    const uint32_t *ids;
    uint32_t count;
} SdkIds;

/* NULL and a message when the file is missing, damaged, or of another format version. */
SdkImage *sdk_image_open(const char *path, char *err, size_t err_cap);
void sdk_image_close(SdkImage *img);
const char *sdk_image_target(const SdkImage *img);      /* "arm64-apple-ios27.3-simulator" */
const char *sdk_image_sdk_build(const SdkImage *img);   /* build number of the SDK it was made from: "24C5057p" */

/* An image is only good for the SDK it was made from. False, with a message that names both
 * build numbers, when `sdk_path` holds another one or none can be read. */
bool sdk_image_matches(const SdkImage *img, const char *sdk_path, char *err, size_t err_cap);

/* ---- Modules ---------------------------------------------------------------------------- */

typedef enum SdkModuleFlag {
    SDK_MOD_SWIFT    = 1u << 0,   /* has a Swift interface */
    SDK_MOD_CLANG    = 1u << 1,   /* has headers */
    SDK_MOD_OVERLAY  = 1u << 2,   /* a cross-import overlay */
    SDK_MOD_RESILIENT = 1u << 3,  /* built with library evolution */
    SDK_MOD_EXPORTS  = 1u << 4,   /* all symbols of its libraries are known to sdk_export */
    /* The language mode it was built in. Neither: a module without a Swift interface, or an image that does not say. */
    SDK_MOD_MODE_5   = 1u << 5,
    SDK_MOD_MODE_6   = 1u << 6,
    /* Its flags were read, and ImplicitOpenExistentials is not on: an `any P` that could be T itself stays one. */
    SDK_MOD_KEEPS_BOXES = 1u << 7,
    SDK_MOD_BESIDE   = 1u << 8,   /* not in the SDK but beside it, in the folders of its platform: only found when -F or -I name them */
} SdkModuleFlag;

typedef enum SdkLinkFlag {
    SDK_LINK_FRAMEWORK = 1u << 0, /* `-framework X`, without it `-lX` */
    SDK_LINK_FORCED    = 1u << 1, /* loaded with every program that imports the module, even if no symbol of it is used */
    SDK_LINK_PART      = 1u << 2, /* has symbols of the module, and the compiler does not name it for `import M`: the library
                                   * of an explicit submodule, or one that every program links */
} SdkLinkFlag;

typedef struct SdkLink {
    const char *name;
    uint32_t flags;               /* SdkLinkFlag */
    SdkModuleId through;          /* if this module is linked too, only its libraries are named; often SDK_NONE */
} SdkLink;

typedef struct SdkModule {
    const char *name;             /* what `import` names */
    const char *abi_name;         /* what symbols name, usually the same */
    const char *link_name;        /* "UIKit" or "swiftObservation": the library with its own symbols */
    const char *install_name;     /* path of the library; "" when unknown */
    bool is_framework;
    uint32_t link_count;          /* all it links, that library first; see sdk_module_link */
    uint32_t flags;               /* SdkModuleFlag */
    SdkIds exports;               /* modules it re-exports, directly */
    SdkIds decls;                 /* its top-level declarations in source order, extensions included */
    SdkIds imports;               /* what its Swift interface imports: directly, in source order, each once,
                                   * those of `exports` too, a submodule as its module. Not in it: the
                                   * module itself (its header part) and what only its headers import, which
                                   * Swift does not see. Empty for a module that has only headers. */
} SdkModule;

uint32_t sdk_module_count(const SdkImage *img);         /* ids 1...count */
SdkModuleId sdk_find_module(const SdkImage *img, StrView name);
bool sdk_module(const SdkImage *img, SdkModuleId id, SdkModule *out);
bool sdk_module_link(const SdkImage *img, SdkModuleId id, uint32_t index, SdkLink *out);

/* What a source file can see: its imports, everything they re-export, the overlays that a
 * pair of imports adds, and Swift with its implicit companions. */
typedef struct SdkScope SdkScope;
SdkScope *sdk_scope_create(SdkImage *img, const SdkModuleId *imports, uint32_t count);
void sdk_scope_free(SdkScope *scope);
bool sdk_scope_has(const SdkScope *scope, SdkModuleId module);

/* A file that sees `declares` and `with` sees `module` too. What `module` declares can be named through `declares`. */
typedef struct SdkOverlay { SdkModuleId module, declares, with; } SdkOverlay;
uint32_t sdk_overlay_count(const SdkImage *img);
bool sdk_overlay(const SdkImage *img, uint32_t index, SdkOverlay *out);   /* false: not in this image */

/* ---- Declarations ----------------------------------------------------------------------- */

typedef enum SdkDeclFlag {
    SDK_DECL_FROM_CLANG       = 1u << 0,   /* sdk_foreign has more */
    SDK_DECL_STATIC           = 1u << 1,
    SDK_DECL_GENERIC          = 1u << 2,   /* has parameters or a where clause of its own */
    SDK_DECL_PROTOCOL_MEMBER  = 1u << 3,   /* a requirement */
    SDK_DECL_EXTENSION_MEMBER = 1u << 4,
    SDK_DECL_CONSTRAINED      = 1u << 5,   /* its extension has a where clause */
    SDK_DECL_INLINABLE        = 1u << 6,   /* has a body, and a symbol */
    SDK_DECL_CLIENT_EMITTED   = 1u << 7,   /* has a body and no symbol: every user emits it;
                                              with INLINABLE: @backDeployed, the symbol may be
                                              missing at run time and the body is used then */
    SDK_DECL_TRANSPARENT      = 1u << 8,
    SDK_DECL_FROZEN           = 1u << 9,
    SDK_DECL_FIXED_LAYOUT     = 1u << 10,  /* frozen, or of a module without library evolution */
    SDK_DECL_USABLE_FROM_INLINE = 1u << 11, /* internal: only bodies in the image may name it */
    SDK_DECL_DISFAVORED       = 1u << 12,
    SDK_DECL_MAIN_ACTOR       = 1u << 13,  /* as stock decides: also through a superclass */
    SDK_DECL_UNAVAILABLE      = 1u << 14,  /* on this platform, or obsoleted at every version */
    SDK_DECL_DEPRECATED       = 1u << 15,
    SDK_DECL_HAS_DEFAULT_IMPL = 1u << 16,  /* a requirement that an extension of the protocol provides */
    SDK_DECL_SPI              = 1u << 17,  /* never returned by a lookup */
    SDK_DECL_STORED           = 1u << 20,  /* a field: of a type with fixed layout these are all, in order */
    SDK_DECL_GENERICS_UNKNOWN = 1u << 18,  /* see sdk_generics */
    SDK_DECL_IMPLICIT         = 1u << 19,  /* made by the compiler: no text states it */
    SDK_DECL_MODE_NAME        = 1u << 21,  /* its name depends on the language mode: see sdk_name_in_mode */
} SdkDeclFlag;

typedef struct SdkDecl {
    AstDeclKind kind;             /* one name each: `var a, b` gives two, `case a, b` gives two */
    const char *name;             /* "init", "subscript", "deinit", the operator; "" for an extension */
    const char *full_name;        /* "animate(withDuration:animations:)" */
    SdkModuleId module;           /* where it is written */
    SdkDeclId parent;             /* type or extension that contains it, or SDK_NONE */
    SdkDeclId nominal;            /* the type it is a member of, or that it extends; SDK_NONE at top level */
    uint32_t flags;               /* SdkDeclFlag */
    uint64_t mods;                /* MOD_* */
    uint32_t introduced;          /* major << 16 | minor << 8 | patch on this platform; 0: always */
    uint32_t deprecated;          /* same; 0: not */
    uint32_t back_deployed_before; /* same; 0: not. The library has the symbol from this version on;
                                     an older deployment target needs the body as a fallback */
    SdkIds members;               /* of a type or extension, in source order */
} SdkDecl;

uint32_t sdk_decl_count(const SdkImage *img);
bool sdk_decl(const SdkImage *img, SdkDeclId id, SdkDecl *out);
bool sdk_decl_brief(const SdkImage *img, SdkDeclId id, AstDeclKind *kind, uint32_t *flags, SdkModuleId *module);

/* The syntax tree without bodies and without the members of a type or extension (its counts
 * are 0: use SdkDecl.members). Same pointer for the same id until the image is closed. A
 * type name in it is written in full ("Swift.Int"). NULL only for an id out of range. */
const AstDecl *sdk_ast(SdkImage *img, SdkDeclId id);

/* The id of a node that sdk_ast or sdk_ast_with_body returned; SDK_NONE for any other. */
SdkDeclId sdk_decl_of_ast(const SdkImage *img, const AstDecl *decl);

/* The same declaration with the bodies of an inlinable or client-emitted function, accessor
 * or initializer. NULL when it has none. Another pointer than sdk_ast's. */
const AstDecl *sdk_ast_with_body(SdkImage *img, SdkDeclId id);

/* What a name in a tree of this image refers to; SDK_NONE for generic parameters and for
 * nodes that are not in the image. Not resolved again: the importer stored it. */
SdkDeclId sdk_type_decl(const SdkImage *img, const AstType *type);

/* True for a node in a tree of this image, even a type without a declaration id such as Builtin.Int64. */
bool sdk_type_in_image(const SdkImage *img, const AstType *type);

/* ---- Lookup ------------------------------------------------------------------------------
 * Constant time. Results are in a fixed order: by module, then source order. They are NOT
 * filtered by scope, availability or constraints. USABLE_FROM_INLINE ones are included. */

/* An earlier name of a declaration for this reader. SDK_NONE as owner means a top-level name. */
bool sdk_add_import_name(SdkImage *img, SdkDeclId id, SdkDeclId owner, StrView name);
/* Import a newtype as its original typedef, and its constants as globals, for this reader. */
bool sdk_import_unwrapped(SdkImage *img, SdkDeclId id);

/* A versioned signature uses the raw type of a wrapper. NULL as position
 * means the version's typedef changes all references to that wrapper. */
bool sdk_add_import_type(SdkImage *img, SdkDeclId wrapper, const AstType *position, SdkDeclId raw);

SdkIds sdk_lookup(const SdkImage *img, StrView name);                     /* top level, all modules */
SdkIds sdk_lookup_in(const SdkImage *img, SdkModuleId module, StrView name); /* written in one module */
SdkIds sdk_module_reach(const SdkImage *img, SdkModuleId module);           /* it and all it re-exports, nearest first */

/* Members with this name of the type itself and of every extension of it, not inherited
 * ones. Nested types and typealiases are members. For a protocol: requirements and the
 * members of its extensions. */
SdkIds sdk_members(const SdkImage *img, SdkDeclId nominal, StrView name);
SdkIds sdk_members_anywhere(const SdkImage *img, StrView name);           /* of all types */
SdkIds sdk_extensions(const SdkImage *img, SdkDeclId nominal);
SdkDeclId sdk_find_nominal(const SdkImage *img, StrView module, StrView path); /* "SwiftUI", "Text.Storage";
                                                                           looks through re-exports */
/* The same in one language mode, 5 or 6: names of the other mode are not found. */
SdkDeclId sdk_find_nominal_in_mode(const SdkImage *img, StrView module, StrView path, uint32_t mode);

/* The names of a declaration in language mode 5 or 6. SdkDecl and the trees have those of mode 5,
 * and the lookups find a declaration under both. So whoever compiles in mode 6 asks here about each
 * result with SDK_DECL_MODE_NAME and leaves it out when the name is another one: with
 * `import NetworkExtension`, `NWEndpoint` is its class in mode 5 and the enum of Network in mode 6,
 * where the class is `__NWEndpoint`. NULL: the name in this mode is not known, or no such id. */
const char *sdk_name_in_mode(const SdkImage *img, SdkDeclId id, uint32_t mode);
const char *sdk_full_name_in_mode(const SdkImage *img, SdkDeclId id, uint32_t mode);

SdkDeclId sdk_superclass(const SdkImage *img, SdkDeclId cls);             /* SDK_NONE: a root class */

typedef struct SdkConformance {
    SdkDeclId nominal;            /* a protocol, for a protocol that inherits another */
    SdkDeclId protocol;
    SdkDeclId decl;               /* the type or extension that states it; its where clause applies */
    const char *witness_table;    /* symbol, "" when there is none (marker, Objective-C) or not known */
    const char *descriptor;       /* conformance descriptor symbol, "" likewise; the base conformance
                                     descriptor when both are protocols */
    bool is_conditional;
    bool is_implied;              /* follows from another one stated by `decl` */
    bool is_unavailable;
} SdkConformance;

/* Stated by the type, by its extensions, or implied by those. Superclasses: ask them. */
uint32_t sdk_conformance_count(const SdkImage *img, SdkDeclId nominal);
bool sdk_conformance_at(const SdkImage *img, SdkDeclId nominal, uint32_t i, SdkConformance *out);
bool sdk_find_conformance(const SdkImage *img, SdkDeclId nominal, SdkDeclId protocol, SdkConformance *out);
SdkIds sdk_conforming_types(const SdkImage *img, SdkDeclId protocol);

/* All operators and precedence groups, for parse_operator_table's callers. */
SdkIds sdk_operators(const SdkImage *img);

/* ---- Signatures without trees ------------------------------------------------------------
 * Enough to drop most candidates of an overloaded name before a tree is built. */

typedef enum SdkParamFlag {
    SDK_PARAM_HAS_DEFAULT = 1u << 0,
    SDK_PARAM_VARIADIC    = 1u << 1,
    SDK_PARAM_INOUT       = 1u << 2,
    SDK_PARAM_FUNCTION    = 1u << 3,   /* a function type, also inside optionals: takes a trailing closure */
    SDK_PARAM_AUTOCLOSURE = 1u << 4,
    SDK_PARAM_ESCAPING    = 1u << 5,
    SDK_PARAM_GENERIC     = 1u << 6,   /* a type parameter, a member type of one, or `some P` */
    SDK_PARAM_EXISTENTIAL = 1u << 7,   /* `nominal` is the protocol when there is only one */
    SDK_PARAM_METATYPE    = 1u << 8,
    SDK_PARAM_TUPLE       = 1u << 9,
    SDK_PARAM_PACK        = 1u << 10,
    SDK_PARAM_SELF        = 1u << 11,  /* `Self` */
} SdkParamFlag;

typedef struct SdkParam {
    const char *label;            /* "" when there is none */
    SdkDeclId nominal;            /* its type through aliases and without optionals; SDK_NONE: see flags */
    SdkDeclId builder;            /* its result builder */
    uint16_t flags;               /* SdkParamFlag */
    uint8_t optionals;            /* how many `?` were taken off */
    uint8_t function_params;      /* of a function type: how many it takes */
    const char *default_symbol;   /* function that makes the default value. NULL with HAS_DEFAULT:
                                     evaluate the expression in the tree at the call */
} SdkParam;

typedef struct SdkSignature {
    const SdkParam *params;       /* valid until the image is closed */
    uint32_t param_count;
    SdkParam result;              /* label "", also the type of a variable, case or subscript */
} SdkSignature;

/* False for a declaration that has no signature, such as a type. */
bool sdk_signature(SdkImage *img, SdkDeclId id, SdkSignature *out);

/* Operator functions with this name, at top level and in every type and extension. */
SdkIds sdk_operator_functions(const SdkImage *img, StrView name);

typedef enum SdkRequirementKind {
    SDK_REQ_CONFORMS = 0,         /* `decl` is the protocol */
    SDK_REQ_SUPERCLASS,           /* `decl` is the class, `other` the type */
    SDK_REQ_SAME_TYPE,
    SDK_REQ_CLASS_BOUND,          /* AnyObject */
    SDK_REQ_SAME_SHAPE,
    SDK_REQ_NOT_COPYABLE, SDK_REQ_NOT_ESCAPABLE,
} SdkRequirementKind;

typedef struct SdkRequirement {
    SdkRequirementKind kind;
    const AstType *subject;       /* `T`, `T.Element` */
    const AstType *other;         /* NULL unless SUPERCLASS, SAME_TYPE or SAME_SHAPE */
    SdkDeclId decl;
    const char *symbol;           /* CONFORMS of a protocol: the descriptor that a conformance names
                                     when it states this (associated or base conformance), or NULL */
} SdkRequirement;

typedef struct SdkGenericParam {
    const char *name;
    uint16_t depth, index;        /* as in symbols */
    bool is_pack;
} SdkGenericParam;

typedef struct SdkGenerics {
    const SdkGenericParam *params;       /* those of the containing types first */
    uint32_t param_count;
    const SdkRequirement *requirements;  /* all that hold: of the containing types, of the
                                            extension and its own, in the order of symbols */
    uint32_t requirement_count;
} SdkGenerics;

/* As the stock compiler states them. For a protocol: its requirement signature, with `Self` as
 * the only parameter, and so also what its associated types must satisfy. An associated type is
 * a member with a tree that holds its default. False: not generic, or not known (then the
 * declaration has SDK_DECL_GENERICS_UNKNOWN and must not be used). */
bool sdk_generics(SdkImage *img, SdkDeclId id, SdkGenerics *out);

/* Every protocol that a protocol inherits, or that a type states or gets by implication,
 * directly or not; without the type itself. Not those of superclasses. */
SdkIds sdk_all_protocols(const SdkImage *img, SdkDeclId id);
SdkIds sdk_superclasses(const SdkImage *img, SdkDeclId cls);              /* nearest first */

/* What a typealias stands for in the end: a type or protocol. SDK_NONE when that is not one
 * declaration (a tuple, a function, a type parameter). For a generic alias the arguments are in
 * its tree. */
SdkDeclId sdk_alias_target(const SdkImage *img, SdkDeclId alias);

/* Attributes that name a declaration, in the order written: property wrappers, result
 * builders, global actors. Those of a parameter are in SdkParam. */
SdkIds sdk_attribute_types(const SdkImage *img, SdkDeclId id);

/* ---- Exported symbols -------------------------------------------------------------------- */

typedef struct SdkExport {
    SdkIds modules;               /* those that link a library with the symbol; more than one library can have it */
    uint32_t introduced;          /* like SdkDecl.introduced: of the newest declaration in its name */
    bool is_version_known;        /* false: no declaration was found for it, and `introduced` says nothing */
} SdkExport;

/* A symbol with its underscore. NO is only as good as SDK_MOD_EXPORTS of the modules that count. */
typedef enum SdkExportAnswer { SDK_EXPORT_DAMAGED = -1, SDK_EXPORT_NO, SDK_EXPORT_YES } SdkExportAnswer;
SdkExportAnswer sdk_export(const SdkImage *img, StrView symbol, SdkExport *out);

/* ---- Symbols ----------------------------------------------------------------------------- */

typedef enum SdkSymbolKind {
    SDK_SYM_ENTITY = 0,           /* function, or the entity name that the others are built from */
    SDK_SYM_GETTER, SDK_SYM_SETTER, SDK_SYM_MODIFY, SDK_SYM_READ,
    SDK_SYM_ALLOC_INIT, SDK_SYM_INIT,
    SDK_SYM_DISPATCH_THUNK,       /* of the function or getter; the others have their own */
    SDK_SYM_DISPATCH_THUNK_SETTER, SDK_SYM_DISPATCH_THUNK_MODIFY, SDK_SYM_DISPATCH_THUNK_ALLOC,
    SDK_SYM_METHOD_DESCRIPTOR, SDK_SYM_METHOD_DESCRIPTOR_SETTER, SDK_SYM_METHOD_DESCRIPTOR_MODIFY,
    SDK_SYM_ASYNC_POINTER,
    SDK_SYM_METADATA, SDK_SYM_METADATA_ACCESSOR, SDK_SYM_NOMINAL_DESCRIPTOR,
    SDK_SYM_PROTOCOL_DESCRIPTOR, SDK_SYM_PROTOCOL_BASE,
    SDK_SYM_ASSOCIATED_TYPE_DESCRIPTOR, SDK_SYM_OPAQUE_DESCRIPTOR,
    SDK_SYM_CASE_TAG, SDK_SYM_FIELD_OFFSET, SDK_SYM_ADDRESSOR, SDK_SYM_VALUE_WITNESSES,
    SDK_SYM_PROPERTY_DESCRIPTOR,  /* for key paths */
    SDK_SYM_DISPATCH_THUNK_READ, SDK_SYM_METHOD_DESCRIPTOR_READ,
    SDK_SYM_DISPATCH_THUNK_ASYNC_POINTER,
    SDK_SYM_DEINIT, SDK_SYM_DEALLOCATOR,         /* of the class, and of its `deinit` if it states one */
    SDK_SYM_METACLASS, SDK_SYM_METADATA_BASE_OFFSET, SDK_SYM_METHOD_LOOKUP,      /* to subclass it */
    SDK_SYM_OPAQUE_UNDERLYING,    /* not a symbol: the mangled result type behind `some`, when the body is
                                     inlinable and all of its branches return the same type */
    SDK_SYM_INIT_ASYNC_POINTER,   /* of SDK_SYM_INIT; that of SDK_SYM_ALLOC_INIT is SDK_SYM_ASYNC_POINTER */
    SDK_SYM_KIND_COUNT
} SdkSymbolKind;

/* The symbol, with its leading underscore, when the SDK's library exports it. NULL when it
 * does not: then the declaration must be emitted here or reached in another way. */
const char *sdk_symbol(const SdkImage *img, SdkDeclId id, SdkSymbolKind kind);

/* The mangled entity ("$s7SwiftUI4TextV") whether or not a symbol exists; NULL if unknown. */
const char *sdk_mangled(const SdkImage *img, SdkDeclId id);
SdkDeclId sdk_decl_by_mangled(const SdkImage *img, StrView mangled);

/* ---- Objective-C and C ------------------------------------------------------------------- */

typedef enum SdkForeignKind {
    SDK_FOREIGN_OBJC_CLASS = 1, SDK_FOREIGN_OBJC_PROTOCOL, SDK_FOREIGN_OBJC_METHOD,
    SDK_FOREIGN_OBJC_PROPERTY,
    SDK_FOREIGN_FUNCTION, SDK_FOREIGN_GLOBAL, SDK_FOREIGN_CONSTANT, /* macro or enumerator: a value */
    SDK_FOREIGN_STRUCT, SDK_FOREIGN_UNION, SDK_FOREIGN_FIELD,
    SDK_FOREIGN_ENUM, SDK_FOREIGN_OPTION_SET, SDK_FOREIGN_ERROR_ENUM, SDK_FOREIGN_ENUM_CASE,
    SDK_FOREIGN_NEWTYPE, SDK_FOREIGN_TYPEDEF, SDK_FOREIGN_CF_CLASS,
} SdkForeignKind;

typedef enum SdkForeignFlag {
    SDK_FOREIGN_RETAINED      = 1u << 0,  /* result at +1 */
    SDK_FOREIGN_CONSUMES_SELF = 1u << 1,
    SDK_FOREIGN_OPTIONAL_REQ  = 1u << 2,
    SDK_FOREIGN_INLINE_ONLY   = 1u << 3,  /* static inline in a header: no symbol */
    SDK_FOREIGN_UNPROTOTYPED_CALL = 1u << 4, /* not callable: variadic and so on */
    SDK_FOREIGN_ERROR_PARAM   = 1u << 5,  /* `throws` stands for a trailing or inner NSError ** */
    SDK_FOREIGN_ASYNC_OF_HANDLER = 1u << 6, /* `async` stands for a completion handler */
    SDK_FOREIGN_DESIGNATED    = 1u << 7,
    SDK_FOREIGN_FACTORY       = 1u << 8,  /* an init that a class method implements */
    SDK_FOREIGN_FROZEN_ENUM   = 1u << 9,
    SDK_FOREIGN_BITFIELD      = 1u << 10,
    SDK_FOREIGN_WEAK_IMPORT   = 1u << 11,
    SDK_FOREIGN_TAGGED        = 1u << 12, /* a C type with a tag of its own, `V` in symbols; without one it is an `a`.
                                             Not in the image: dcl_foreign answers it for types */
    SDK_FOREIGN_SELF_PARAM    = 1u << 16, /* a function whose name in Swift is a member's: `offset` is the index of self,
                                             UINT32_MAX for a static member or an init */
    SDK_FOREIGN_HIDES         = 1u << 13, /* an init in the @interface itself: when Swift does not see it, the class does
                                             not inherit it either. In the tables only, not in the image */
    SDK_FOREIGN_MISSING_INITS = 1u << 14, /* a class marked @_hasMissingDesignatedInitializers: no subclass inherits an init */
    SDK_FOREIGN_INNER_POINTER = 1u << 20, /* the result points into the object: whoever calls keeps that alive */
    SDK_FOREIGN_POINTER_SEEN  = 1u << 21,  /* a method or property with a C pointer as its result, and the attribute that
                                             gives INNER_POINTER was looked for. Older images lack both */
    SDK_FOREIGN_OBJC_MEMBERS  = 1u << 22, /* a class whose header or API notes say so: it counts as marked @objcMembers */
    SDK_FOREIGN_HANDLER_FLAG_BOOL   = 1u << 23, /* completion block has BOOL flag (0-based idx in error_param when !ERROR_PARAM) */
    SDK_FOREIGN_HANDLER_FLAG_TRUE   = 1u << 24, /* with HANDLER_FLAG_BOOL: throws on true instead of false */
    SDK_FOREIGN_HANDLER_UNSUPPORTED = 1u << 25, /* unhandled async/handler error convention; refuse cleanly */
    SDK_FOREIGN_ERROR_NONNULL       = 1u << 26, /* swift_error(nonnull_error): throws iff *outError != nil */
    SDK_FOREIGN_ERROR_ZERO          = 1u << 27, /* swift_error(zero_result): throws iff result is 0/false/nil */
    SDK_FOREIGN_ERROR_NONZERO       = 1u << 28, /* swift_error(nonzero_result): throws iff result is nonzero/true */
    SDK_FOREIGN_HANDLER_ERR_FIRST   = 1u << 29, /* completion block has NSError* at parameter 0 instead of last */
    SDK_FOREIGN_HANDLER_FLAG_NARG   = 1u << 30  /* HANDLER_FLAG_BOOL validated for arbitrary N-arg blocks (1-based idx) */
} SdkForeignFlag;

typedef struct SdkForeign {
    SdkForeignKind kind;
    uint32_t flags;               /* SdkForeignFlag */
    const char *c_name;           /* symbol without underscore, runtime class or protocol name */
    const char *selector;         /* method, or the getter of a property; of a CF class the Objective-C class
                                     that its header bridges it to, empty: none or not recorded */
    const char *setter;           /* "" when readonly */
    const char *encoding;         /* type encoding of the method, getter or C value */
    const char *setter_encoding;  /* of a FUNCTION that is the getter of a property: the c_type of the setter */
    const char *c_type;           /* canonical C type of a function, global or field; of an Objective-C class its superclass */
    uint32_t size, align;         /* of a type */
    uint32_t offset;              /* of a field; bits for BITFIELD. With SELF_PARAM: which parameter is self */
    uint32_t bits;                /* width of a bit field. With SELF_PARAM: which parameter of the setter is self */
    int64_t int_value;            /* constant or enumerator */
    double float_value;           /* when value_kind is 2 */
    const char *str_value;        /* when value_kind is 3, or lowercase hex bytes when value_kind is 4. Of an
                                     OBJC_PROPERTY: its attributes as the runtime has them, `T@"NSString",R,C`;
                                     "" when not known. Of an ERROR_ENUM: the C name of its error domain */
    uint8_t value_kind;           /* 0 none, 1 integer, 2 floating point, 3 string, 4 raw bytes (hex in str_value) */
    uint32_t error_param;         /* index in the C or selector parameters of the NSError ** */
    uint32_t handler_param;       /* likewise of the completion handler */
    const char *c_body;           /* INLINE_ONLY: "{ ... }" after the preprocessor, so without macros; NULL when
                                     the header has none. Names in it are C names: sdk_by_c_name */
    const char *c_params;         /* INLINE_ONLY: names of the parameters, separated by commas */
} SdkForeign;

bool sdk_foreign(const SdkImage *img, SdkDeclId id, SdkForeign *out); /* false: not FROM_CLANG */
SdkDeclId sdk_objc_class(const SdkImage *img, StrView runtime_name);
SdkIds sdk_by_selector(const SdkImage *img, StrView selector);

/* Everything imported under a C name, without underscore: functions, globals, constants, enumerators, types
 * and typedefs ("CGRect", "struct CGRect" is found as "CGRect"). In the order of modules. */
SdkIds sdk_by_c_name(const SdkImage *img, StrView c_name);

#ifdef __cplusplus
}
#endif

#endif /* SDK_IMAGE_H */
