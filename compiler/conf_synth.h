/*
 * conf_synth.h - derived members as syntax trees.
 *
 * The result is ordinary Swift that takes the same way through the compiler as written code. What it does, in which
 * order it evaluates and what it throws match the stock compiler exactly. Derived code calls the type `Self` and its
 * cases `.a`, so that no name of the module can come in between.
 *
 *   conf_synth.c          which members to derive, facts from files, the entry point
 *   conf_synth_value.c    Equatable, Hashable, Comparable (enums), CaseIterable, RawRepresentable, CodingKey
 *   conf_synth_codable.c  Encodable and Decodable with CodingKeys, for structs, classes and enums
 */
#ifndef CONF_SYNTH_H
#define CONF_SYNTH_H

#include "desugar.h"

typedef enum { CONF_NO = 0, CONF_YES, CONF_UNKNOWN } ConfAnswer;

/* A part of a type that must conform for the derived member to be right: a stored property or a value of a case. */
typedef struct {
    const AstDecl *type;        /* whose part it is */
    const AstDecl *where;       /* what states the conformance */
    const AstDecl *property;    /* NULL: a value of a case */
    StrView name;               /* of the property */
    const AstType *written;     /* NULL: the property has no annotation */
    const char *proto;
    SrcLoc loc;
} ConfPart;

/* What a file does not tell. Callbacks may be NULL: then the answer is CONF_UNKNOWN. */
typedef struct {
    void *ctx;
    /* Does `type`, as written inside `where`, conform to the standard protocol `proto` ("Equatable")? For a protocol
     * in an inheritance clause: does it inherit from `proto`? */
    ConfAnswer (*conforms)(void *ctx, const AstDecl *where, const AstType *type, const char *proto);
    /* The type of a stored property without annotation, of the type `in`. */
    AstType *(*binding_type)(void *ctx, const AstDecl *in, const AstPatternBinding *b);
    /* Is `type`, as written inside `where`, a class? Asked about the first name after a class. */
    ConfAnswer (*is_class)(void *ctx, const AstDecl *where, const AstType *type);
    /* Is `type`, as written inside `where`, an Optional under the generic requirements that hold in `holds`? An alias of
     * one is, and T in `extension S: Encodable where T == Int?`. What only takes `nil` is not.
     * With CONF_YES, *wrapped is what is in it as one writes it in `holds`, or NULL if that is not known. */
    ConfAnswer (*is_optional)(void *ctx, const AstDecl *where, const AstDecl *holds, const AstType *type,
                              const AstType **wrapped);
    /* The derived member does not depend on the answer, so it can be looked up when more is known. False: it cannot. */
    bool (*check_later)(void *ctx, const ConfPart *part);
} ConfFacts;

typedef struct {
    AstDecl *type;              /* the struct, enum, class or actor */
    AstDecl *where;             /* the type or the extension that states the conformance; members belong there */
    const char *proto;          /* "Equatable", "Decodable" ... */
    bool implied;               /* not written: enums without associated values are Equatable and Hashable, raw types
                                 * give RawRepresentable */
    AstDecl **members;          /* derived declarations. Names with a fixed spelling in symbols are kept:
                                 * __derived_struct_equals, __derived_enum_equals, __derived_enum_less_than, CodingKeys */
    const char **requirements;  /* members[i] meets this requirement: "==", "hash(into:)", "hashValue"; NULL: helper */
    AstDecl **homes;            /* members[i] belongs in this declaration; NULL: in `where`. CodingKeys always belong in the
                                 * type itself, also if an extension states the conformance */
    uint32_t member_count;
    bool hashes_by_hand;        /* `hash(into:)` is written: only `hashValue` is derived, whatever the parts are */
    bool has_hash_value;        /* `hashValue` is supplied, including by a protocol extension */
} ConfDerived;

/* A type whose members are not derived. Its refusals are one row in the list of the context. */
typedef struct {
    const AstDecl *type;
    uint32_t file;              /* index in `files` */
    uint32_t first, count;      /* refusals */
} ConfRefused;

typedef struct {
    ConfDerived *items;
    uint32_t count, cap;
    ConfRefused *refused;       /* in source order */
    uint32_t refused_count, refused_cap;
} ConfDerivedList;

/* Find every conformance in the module whose members must be derived, and derive them. The trees of the files do not
 * change. A type whose derivation is not certain is refused through ds_refuse and left out; returns false then. `facts`
 * are those of conf_facts_from_files for the same files; NULL: nothing is known about what they do not declare. */
bool conf_synthesize(DsCtx *c, const ConfFacts *facts, SourceFile *const *files, uint32_t file_count,
                     ConfDerivedList *out);

/* The protocols whose members can be derived ("Equatable"), and the requirements that such members meet ("hash(into:)").
 * Sets of them are bits in this order. */
#define CONF_PROTOCOL_COUNT 8
#define CONF_REQUIREMENT_COUNT 15
extern const char *const conf_protocol_names[CONF_PROTOCOL_COUNT];
extern const char *const conf_requirement_names[CONF_REQUIREMENT_COUNT];

/* Where a type is written, and whose generic requirements hold there: an extension says more than its type. */
typedef struct {
    const AstDecl *where;       /* NULL: at the top level of the file */
    const AstDecl *holds;
    uint32_t file;              /* index in `files` */
    bool heritage;              /* after the colon, before members of `where` enter scope */
} ConfPlace;

/* What a name in an inheritance clause means that the files do not declare. */
typedef struct {
    ConfAnswer is_protocol;     /* also a composition of protocols, by any alias. NO: a type */
    uint32_t says;              /* it is one of the protocols itself, or a composition with some */
    uint32_t implies, unknown;  /* what conforms to it conforms to these, or perhaps */
    uint32_t supplies;          /* requirements that extensions meet, or perhaps: of a protocol it leads to that is not
                                 * one of the eight, or in a module that does not declare the protocol. Of a class:
                                 * those that its members meet, or perhaps */
    uint32_t supplies_certain;  /* subset of supplies guaranteed by unconditional public protocol extensions */
} ConfName;

/* Answers about what the files do not declare. All of it comes from real declarations: nothing here knows a library.
 * Callbacks may be NULL: then nothing is known. */
typedef struct {
    void *ctx;
    /* Can it be asked about a type that is written inside `d`? If not, it is asked about what is around `d`. */
    bool (*knows_place)(void *ctx, const AstDecl *d);
    /* As in ConfFacts, but a protocol is taken for the type `any P`. */
    ConfAnswer (*conforms)(void *ctx, const ConfPlace *at, const AstType *type, const char *proto);
    bool (*name)(void *ctx, const ConfPlace *at, const AstType *type, ConfName *out);
    ConfAnswer (*is_class)(void *ctx, const ConfPlace *at, const AstType *type);
    /* Does the `init()` of this class throw? */
    ConfAnswer (*init_throws)(void *ctx, const ConfPlace *at, const AstType *type);
    /* Is there a member that codes what has raw values of this type, for this requirement: "encode(to:)"? */
    ConfAnswer (*codes_raw_value)(void *ctx, const ConfPlace *at, const AstType *raw, const char *requirement);
    /* Is it an Optional, once it is reduced where the conformance is stated? Then `wrapped` is what it holds. */
    ConfAnswer (*is_optional)(void *ctx, const ConfPlace *at, const AstType *type, const AstType **wrapped);
    AstType *(*binding_type)(void *ctx, const AstDecl *in, const AstPatternBinding *b);
    /* Are they the same type? One that is written with generic parameters can become any type: not known. */
    ConfAnswer (*same_type)(void *ctx, const ConfPlace *at, const AstType *type, const ConfPlace *other_at,
                            const AstType *other);
    /* Does `type` (whose conformance stands at `where`) satisfy `constraint` written at `at`? */
    ConfAnswer (*satisfies)(void *ctx, const AstDecl *type, const AstDecl *where, const ConfPlace *at,
                            const AstType *constraint);
    /* Is `type`, written at `at`, the standard `Bool` type? */
    ConfAnswer (*is_bool)(void *ctx, const ConfPlace *at, const AstType *type);
    bool (*check_later)(void *ctx, const ConfPart *part);
} ConfOutside;

/* What the files say, and `outside` about everything else. */
const ConfFacts *conf_facts_from_files(Arena *arena, SourceFile *const *files, uint32_t file_count,
                                       const ConfOutside *outside);

/* Calls `found` for every type alias that leads back to itself, at the first one of the circle, and says whether there was
 * one. No other question about types may be asked before: whoever follows such an alias comes to no end. The files are
 * those after their `#if` are decided. */
typedef void (*ConfFoundAlias)(void *ctx, const AstDecl *alias, uint32_t file);
bool conf_alias_circles(Arena *arena, SourceFile *const *files, uint32_t file_count, ConfFoundAlias found, void *ctx);

/* The raw value of a case of an enum whose raw type is an integer, as the 64 bits of the number: what is written, else one
 * more than that of the case `before` it (NULL: the first). False: not known. */
bool conf_raw_number(const AstEnumCaseElem *e, const uint64_t *before, uint64_t *out);

/* ---- Between the conf_synth*.c files ---- */

/* What the attributes of a case say about its existence. */
typedef struct {
    bool marked;                    /* some @available is written, whatever it says */
    bool gone;                      /* cannot be used where the module runs */
    uint32_t since;                 /* the first version of the system that has it, if not every one does; or 0 */
} ConfExistence;

/* False, after a refusal: it is not known what is built for. */
bool conf_case_existence(DsCtx *c, const AstDecl *decl, ConfExistence *out);

/* Is it an attribute that makes something belong to a global actor? */
bool conf_is_global_actor(const DsCtx *c, const AstAttr *a);

/* The superclass of a class. All CONF_NO for other types and for a class without one. */
typedef struct {
    ConfAnswer exists;
    ConfAnswer init_throws;         /* does the `init()` that a derived `init(from:)` runs throw? */
    ConfAnswer encodable, decodable;
} ConfSuperclass;

/* The stored properties, cases and conformances of one type, collected over its extensions. */
typedef struct {
    AstDecl *decl;                  /* the type */
    SourceFile *file;
    AstPatternBinding **stored;     /* instance stored properties in source order, one name per binding */
    AstDecl **stored_decls;
    uint32_t stored_count;
    AstEnumCaseElem **cases;
    uint32_t case_count;
    AstDecl **extensions;           /* in all files */
    uint32_t extension_count;
    const AstType *raw_type;        /* enum with a raw type, or NULL */
    uint64_t access;                /* MOD_* as written on the type or on the extension around it (`private` there is
                                     * MOD_FILEPRIVATE); 0: none is written, so internal */
    AstDecl **parents;              /* the types around it, innermost first; also through extensions of them */
    uint32_t parent_count;
    ConfSuperclass superclass;
    bool noncopyable;              /* Self was declared with ~Copyable */
} ConfSubject;

bool conf_derive_equatable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_hashable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_comparable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_case_iterable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_raw_representable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_coding_key(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_encodable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
bool conf_derive_decodable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out);
void conf_add_member(DsCtx *c, ConfDerived *d, AstDecl *member, const char *requirement);
/* For a member that does not belong in d->where. */
void conf_add_member_in(DsCtx *c, ConfDerived *d, AstDecl *home, AstDecl *member, const char *requirement);

#endif /* CONF_SYNTH_H */
