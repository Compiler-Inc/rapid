/*
 * conf.h - protocols and conformances from a description.
 *
 * Built on rt_type.h: types, declarations, signatures and names come from there. This header adds what a protocol
 * requires (ConfProtocol) and how a type meets it (ConfConformance). No file looks for a particular protocol, type or
 * shape: everything follows from the description.
 *
 *   conf_proto.c    protocol descriptors, requirement and associated type records, reflection, default witnesses,
 *                   and for protocols of a module that evolves: method descriptors and dispatch thunks
 *   conf_record.c   conformance descriptors, witness tables, generic tables and their instantiation, accessors for
 *                   associated types and conformances, cached tables (`WL`)
 *   conf_abi.c      where every argument and result of a function is: registers, stack or memory (conf_abi.h)
 *   conf_thunk.c    witness thunks: from the requirement's convention to that of the function that meets it. These two
 *                   move into the lowering of one/; the files above do not use them
 *   conf_synth*.c   derived members as syntax trees (conf_synth.h)
 *
 * The rules of rt_type.h hold here too: refuse instead of guessing, no tables that can overflow, no limits on names,
 * counts or nesting, and emitting the same thing twice is a no-op.
 */
#ifndef CONF_H
#define CONF_H

#include "rt_type.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- What a protocol requires ---- */

typedef struct {
    const char *name;
    const RtType *default_type;     /* in terms of Self = PARAM(0,0), or NULL */
} ConfAssociated;

/* One entry of the witness table. A property has a getter, and if it can be set also a setter and a modify
 * coroutine, in this order. */
typedef struct {
    RtMethodKind kind;
    const RtDecl *member;           /* FUNC (also for an init), VAR or SUBSCRIPT whose parent is the protocol. `sig` has
                                     * Self at depth 0 and the member's own parameters at depth 1 */
    const RtDecl *override_of;      /* the requirement of an inherited protocol that this one repeats, or NULL. It then
                                     * has an entry only if Swift gives it one */
    bool async;                     /* GETTER: `get async`. For functions the type tells it. Only descriptors know it so
                                     * far; thunks are refused */
    const char *descriptor;         /* its `Tq` if the caller has it; NULL: made from `member`, whose type is then needed */
    const char *resilient_default;  /* default witness that the descriptor of a resilient protocol points to, or NULL */
} ConfRequirement;

typedef struct {
    const RtDecl *decl;             /* RT_DECL_PROTOCOL: name, access, class_bound, inherited, `resilient` seen from
                                     * another module */
    const RtRequirement *reqs;      /* the requirement signature without Self: P itself, in Swift's order: inherited
                                     * protocols, conformances of associated types, same-type requirements */
    size_t nreqs;
    const ConfAssociated *assocs;   /* only those that the protocol declares; the order of the table is Swift's */
    size_t nassocs;
    const ConfRequirement *members; /* in source order */
    size_t nmembers;
    bool evolves;                   /* its own module is built for library evolution */
    unsigned inverse;               /* bit 0: ~Copyable, bit 1: ~Escapable on Self */
} ConfProtocol;

/* The entries of the witness table after the conformance descriptor, in table order. Used by descriptors, tables,
 * dispatch and existentials alike, so that they cannot disagree. */
typedef struct {
    enum { CONF_E_BASE = 0,         /* inherited protocol: reqs[index] */
           CONF_E_ASSOC_TYPE,       /* assocs[index] */
           CONF_E_ASSOC_CONFORMANCE,/* reqs[index], subject is an associated type */
           CONF_E_MEMBER } kind;    /* members[index] */
    size_t index;
    const char *descriptor;         /* symbol that names the entry: Tb, Tl, Tn, Tq. NULL for a member of a protocol that
                                 * does not evolve */
} ConfEntry;
/* Entry i is in word i + 1 of the table. NULL after a refusal. */
const ConfEntry *conf_entries(RtEmit *e, const ConfProtocol *p, size_t *count);

/* ---- conf_proto.c ---- */

/* The descriptor and everything that belongs to it, for a protocol of this file. */
bool conf_emit_protocol(RtEmit *e, const ConfProtocol *p);
/* Supply code with the compiler's lowered signatures. Indices are into members and reqs respectively. */
typedef struct {
    void *with;
    bool (*dispatch)(void *with, size_t member);
    bool (*accessor)(void *with, const char *symbol, size_t requirement);
} ConfProtocolCode;
bool conf_emit_protocol_using(RtEmit *e, const ConfProtocol *p, const ConfProtocolCode *code);

/* conf_tree.c: the same from the syntax tree, for the path in sema.c. Inherited protocols must be declared in this module.
 * `find` looks up a name in the program: false if it is not certain what it means, *decl NULL if the program declares
 * nothing of that name. *entries: the number of entries, inherited protocols and associated types included. */
struct AstDecl;
typedef bool (*ConfFind)(void *ctx, StrView name, const struct AstDecl **decl, bool *same_file);
bool conf_emit_tree_protocol(CgModule *mod, const struct AstDecl *d, const char *module_name, ConfFind find, void *ctx,
                             char *symbol, size_t symbol_cap, size_t *entries, char *reason, size_t reason_cap);
/* The conformance of a struct without parameters; `stated` is the struct or the extension that states it, symbols[] the
 * witnesses in table order, *table the symbol of the table. */
bool conf_emit_tree_conformance(CgModule *mod, const struct AstDecl *type, const struct AstDecl *stated,
                                const struct AstDecl *proto, const char *module_name, ConfFind find, void *ctx,
                                const char *const *symbols, size_t nsymbols, char *table, size_t table_cap,
                                char *reason, size_t reason_cap);

/* ---- How a type conforms ---- */

typedef enum {
    CONF_W_FUNCTION = 0,    /* call `symbol` */
    CONF_W_CLASS_METHOD,    /* call through the vtable of the class that has `method` */
    CONF_W_STORED,          /* the stored property `field` of the type: no function is needed */
    CONF_W_ENUM_CASE,       /* the case `enum_case` meets a static requirement */
    CONF_W_REQUIREMENT,     /* Self is an existential or a parameter: call its own witness (self-conforming) */
    CONF_W_RUNTIME_DEFAULT, /* leave it out; the resilient protocol's default is used */
} ConfWitnessKind;

typedef struct {
    ConfWitnessKind kind;
    const RtDecl *member;           /* what was declared: its own type, labels, signature, mutating, static. For a member
                                     * of a protocol extension `parent` is that extension and Self its PARAM(0,0) */
    const char *symbol;             /* FUNCTION */
    const RtType *const *subst;     /* the member's generic arguments, outermost first, in terms of the conformance's
                                     * parameters followed by those of the requirement */
    size_t nsubst;
    const RtMethod *method;         /* CLASS_METHOD */
    const RtField *field;           /* STORED */
    const RtCase *enum_case;        /* ENUM_CASE */
} ConfWitness;

typedef struct ConfConformance ConfConformance;

/* How a conformance that another one needs is found. */
typedef struct {
    const ConfConformance *own;     /* described in this object, or NULL: rt_emit_witness_table finds it */
    /* For own == NULL, what is known about its table. A table that is constant here must be so for every object, so a
     * conformance that others can see is refused if this stays unknown and does not follow from the declarations. */
    enum { CONF_TABLE_UNKNOWN = 0, CONF_TABLE_CONSTANT, CONF_TABLE_DEPENDENT } table;
    const char *symbol;             /* CONSTANT: its symbol, `WP` */
    bool weak_import;               /* CONSTANT: symbol may be absent on older deployment targets */
} ConfRef;

/* Who writes the functions that find tables while the program runs. Each defines `symbol` in __text and leaves the table
 * in x0; the metadata that they get may be incomplete. */
typedef struct {
    void *with;
    /* The table that proto->reqs[requirement] asks for. Gets the metadata of the type in question, that of Self and the
     * table of Self. */
    bool (*accessor)(void *with, const char *symbol, size_t requirement);
    /* Gets a new table, which has its conditions already, and the metadata of Self. Word words[i] of it becomes the table
     * that proto->reqs[requirements[i]] asks for. */
    bool (*instantiation)(void *with, const char *symbol, const size_t *requirements, const size_t *words, size_t n);
} ConfCode;

struct ConfConformance {
    const RtType *type;             /* the type with its own parameters as arguments; a class for all its subclasses */
    const ConfProtocol *proto;
    const RtDecl *context;          /* module or EXTENSION that declares it. Another module than those of the type and of
                                     * the protocol makes it retroactive */
    const RtGenericSig *sig;        /* the type's signature with the conditions, or NULL if not generic */
    const RtRequirement *conditions;/* the part of `sig` that the type does not have; stored in the table */
    size_t nconditions;
    const RtType *const *assoc_types;   /* for proto->assocs, in terms of `sig` */
    const ConfRef *refs;            /* for proto->reqs: base and associated conformances; may be NULL */
    const char *const *symbols;     /* for proto->members: what the table points to, the thunk (for an async requirement
                                     * its `Tu` record). NULL: left out, the default of a resilient protocol is used */
    const ConfWitness *witnesses;   /* for proto->members; only conf_emit_witness reads this */
    const RtType *global_actor;     /* isolated conformance, or NULL. An isolation that is not known is refused before
                                     * this is made */
    bool preconcurrency, unchecked;
    bool imported;                  /* importing a header gave it to the type: each object that needs it has its own copy,
                                     * its names have no module, and `context` is the module of the header */
    const ConfCode *code;           /* NULL: conf_record.c writes them with rt_emit_metadata and rt_emit_witness_table */
};

/* ---- conf_record.c ---- */

/* The descriptor, its record and the table or its pattern, with all accessors, but not the witnesses: the caller names
 * them in c->symbols and emits them itself, before or after this. `Wl` is written by conf_emit_table_accessor, for those
 * who call it. */
bool conf_emit_conformance(RtEmit *e, const ConfConformance *c);
/* The symbol of a table with a constant address (`WP`), or NULL without a refusal. */
const char *conf_static_table(RtEmit *e, const ConfConformance *c);
/* The symbol of the descriptor `Mc`; `external` tells whether another object defines it. */
const char *conf_descriptor_symbol(RtEmit *e, const ConfConformance *c, bool *external);
/* Leave the table in x0. `env` gives the arguments of c->sig. rt_emit_witness_table calls this for conformances that
 * are described here. */
bool conf_emit_table(RtEmit *e, const ConfConformance *c, const RtType *type, const RtEnv *env);

/* `symbol`: a function that returns the table of `type`, which conforms through `c` and has no parameters. Asks the
 * runtime once. Nothing is written if the symbol is defined already. */
bool conf_emit_table_accessor(RtEmit *e, const ConfConformance *c, const RtType *type, const char *symbol);

/* ---- conf_thunk.c ---- */

/* The witness of proto->members[index]: a private function with the requirement's convention. Returns its symbol, or
 * for async requirements that of its `Tu` record. */
const char *conf_emit_witness(RtEmit *e, const ConfConformance *c, size_t index);
/* The same code for a requirement of a protocol that evolves: call entry `index` through a table (`Tj`). */
bool conf_emit_dispatch_thunk(RtEmit *e, const ConfProtocol *p, size_t index);

/* ---- Names ---- */

/* "_$s<type><protocol><module><suffix>" for WP, Mc, WI, WG, Wl, WL and others with the same form. */
const char *conf_symbol(RtEmit *e, const ConfConformance *c, const char *suffix);
/* The witness thunk `TW` of a requirement; the base conformance `Tb`, `Tn`, `WT`, `Wb` and associated type `Wt`. */
const char *conf_witness_symbol(RtEmit *e, const ConfConformance *c, const ConfRequirement *r);
const char *conf_assoc_symbol(RtEmit *e, const ConfConformance *c, const ConfEntry *entry);
/* What the table points to for BASE and ASSOC_CONFORMANCE: a reference to the function of that name. */
const char *conf_assoc_reference(RtEmit *e, const ConfConformance *c, const ConfEntry *entry);

#ifdef __cplusplus
}
#endif

#endif /* CONF_H */
