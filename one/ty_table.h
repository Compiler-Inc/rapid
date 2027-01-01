/*
 * ty_table.h: what the ty_*.c files share. Private to them.
 *
 * Every interned record sits in a node with a pointer to its table, because ty_print has no context to ask.
 *
 * Same-type reasoning works on strings of symbols: the type `$0_0.[Q]A.[P]B` is the string `$0_0 [Q:A] [P:B]`, and
 * `T: P` is the rule `T [P] => T`. What a protocol demands is a rule that starts with the protocol itself, so it holds
 * behind anything that conforms: `[Q:A] [P] => [Q:A]`. Completing such rules (Knuth and Bendix) gives each class of
 * equal types one shortest string. TyMachine holds the rules of one signature; those of the protocols are shared.
 */
#ifndef RAPIDC_ONE_TY_TABLE_H
#define RAPIDC_ONE_TY_TABLE_H

#include "dcl.h"
#include "ir.h"

/* ---- Hashing ---- */

typedef struct TyMap {              /* open addressing; keys are compared by the caller */
    uint64_t *hashes;               /* 0: empty */
    const void **values;
    uint32_t cap, count;
} TyMap;
static inline uint64_t ty_mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9e3779b97f4a7c15u;
    return h ^ (h >> 29);
}
static inline uint64_t ty_mix_ptr(uint64_t h, const void *p) { return ty_mix(h, (uint64_t)(uintptr_t)p); }
uint64_t ty_mix_sv(uint64_t h, StrView s);
/* Walks over the entries with this hash: start with *at = 0. NULL at the end. */
const void *ty_map_next(const TyMap *m, uint64_t hash, uint32_t *at);
void ty_map_add(Arena *arena, TyMap *m, uint64_t hash, const void *value);

/* ---- Nodes ---- */

typedef struct TyTable TyTable;
typedef struct TyMachine TyMachine;

/* How a declaration is written, collected when it is first used in a type. */
typedef struct TyNamePart {
    StrView name;
    uint32_t own_params;            /* generic parameters declared at this level, as far as the source tree says */
} TyNamePart;
typedef struct TyName {
    const Dcl *decl;
    const char *full;               /* set instead of `parts` if something else than types is around it */
    const TyNamePart *parts;        /* module first */
    uint32_t part_count, param_count;
    const StrView *primary;         /* of a protocol: the names in <...> */
    uint32_t primary_count;
    const Dcl *const *primary_roots;    /* the declarations; set by ty_name_facts */
    DclList family;                 /* the protocol and all it inherits; the same */
    bool class_bound;               /* the same */
    bool has_root;                  /* of a class: its superclasses are known to come to an end */
} TyName;

/* Types nested deeper than this are not made, the answer is TY_UNKNOWN: everything here walks them by recursion, and
 * `class A<T>: B<A<A<T>>>` leads to types without end. The parser stops at a quarter of it. */
enum { TY_NESTED_MOST = 4096 };

typedef struct TyNode { Ty ty; TyTable *table; uint32_t depth; } TyNode;
typedef struct TySigNode {
    GenSig sig;
    TyTable *table;
    TyMachine *machine;
    bool minimal;                   /* ty_sig gives it back as it is */
} TySigNode;
typedef struct TySubstsNode { Substs subs; TyTable *table; } TySubstsNode;
typedef struct TyConfNode { Conf conf; TyTable *table; bool plain; /* looking it up gives the same */ } TyConfNode;

static inline TyTable *ty_table_of(const Ty *t) { return ((const TyNode *)(const void *)t)->table; }

struct TyTable {
    Arena *arena;
    TyMap types, sigs, substs, confs;
    uint32_t type_count, sig_count, substs_count, conf_count;
    TyMap names;                    /* Dcl -> TyName */
    TyMap substituted, reduced, conformances;       /* answers that will not change */
    TyMap exist_machines;           /* EXIST -> TyMachine */
    struct TyRules *rules;          /* ty_rules.c */
};
static inline TyTable *ty_table(OneCx *cx) { return cx->module->types; }

const TyName *ty_name(OneCx *cx, const Dcl *d);         /* enters it if it is new */
const TyName *ty_name_known(const TyTable *table, const Dcl *d);    /* NULL: never entered */
/* Adds what an existential needs to know of a protocol. False: not known. */
bool ty_name_facts(OneCx *cx, const Dcl *proto);

/* ty_sig for what the protocol `proto` demands of its Self (dcl_proto_reqs). There a requirement stays although it also
 * follows from `$0_0.[P]A: P`, because that says it only thanks to this very requirement. Of protocols that demand each
 * other in a circle, one says it for all. */
const GenSig *ty_req_sig(OneCx *cx, const Dcl *proto);

/* ASSOC exactly as given: not resolved, not reduced. */
const Ty *ty_assoc_raw(OneCx *cx, const Ty *base, const Dcl *assoc);
const GenSig *ty_find_sig(OneCx *cx, const GenSig *sig);     /* NULL: not made yet */
const GenSig *ty_intern_sig(OneCx *cx, const GenSig *sig);
const Conf *ty_intern_conf(OneCx *cx, const Conf *conf);
static inline const Conf *ty_simple_conf(OneCx *cx, ConfKind kind, const Ty *t, const Dcl *proto) {
    Conf c = {.kind = kind, .type = t, .proto = proto};
    return ty_intern_conf(cx, &c);
}

/* The first type below ASSOC: PARAM, OPENED, OPAQUE or PACK_ELEMENT. */
static inline const Ty *ty_head(const Ty *t) {
    while (t->kind == TY_ASSOC) t = t->as.assoc.base;
    return t;
}
static inline bool ty_is_param_like(const Ty *t) {
    TyKind k = ty_head(t)->kind;
    return k == TY_PARAM || k == TY_OPENED || k == TY_OPAQUE || k == TY_PACK_ELEMENT;
}
/* Position of a parameter in GenSig.params; UINT32_MAX: not one of this signature. */
uint32_t ty_param_index(const GenSig *sig, uint32_t depth, uint32_t index);

/* ---- Rebuilding a type (ty_subst.c) ---- */

typedef ONE_VEC(const Ty *) TyVec;
typedef struct TyMapper TyMapper;
struct TyMapper {
    /* The replacement of a whole type, or NULL to go on with its parts. */
    const Ty *(*leaf)(OneCx *cx, TyMapper *m, const Ty *t);
    /* Pack expansion in a list: appends what takes its place. NULL: like any other type. */
    void (*expand)(OneCx *cx, TyMapper *m, const Ty *expansion, TyVec *out);
    uint32_t mask;                  /* types without any of these TY_HAS_* stay as they are */
    TyMachine *env;                 /* conformances of new types are looked up here; NULL outside generic code */
    bool inside_lfunc;              /* `env` is that of the lowered function with its own generics that is rebuilt */
    uint32_t steps;                 /* types asked about; from TY_MAP_KEEPS on what became of them is kept in `seen`, */
    TyMap seen;                     /* as a type can have the same part in any number of places */
};
enum { TY_MAP_KEEPS = 256 };
/* Levels of nesting; the steps of an associated type count too. */
uint32_t ty_depth(const Ty *t);
const Ty *ty_map(OneCx *cx, TyMapper *m, const Ty *t);
const Ty *ty_map_parts(OneCx *cx, TyMapper *m, const Ty *t);    /* without asking `leaf` about `t` itself */

/* ---- Rules (ty_rules.c) ---- */

typedef uint32_t TySym;
typedef struct TyTerm { const TySym *s; uint32_t n; } TyTerm;

typedef enum TyProtoState { TY_PROTO_NEW = 0, TY_PROTO_OPEN, TY_PROTO_READY, TY_PROTO_BAD } TyProtoState;
typedef struct TyProtoAssoc {
    StrView name;
    const Dcl *root;                /* the declaration that overrides no other: the one that types mention */
    bool here;                      /* declared in this protocol, not only inherited */
    bool noncopyable, nonescapable;
} TyProtoAssoc;
typedef struct TyProto {
    const Dcl *decl;
    TyProtoState state;
    TySym sym;
    ONE_VEC(struct TyProto *) bases;    /* all inherited ones */
    ONE_VEC(TyProtoAssoc) assocs;       /* inherited ones included, one per name */
    const GenReq *reqs;
    uint32_t req_count;
    bool class_bound, noncopyable, nonescapable;
    uint32_t number;                    /* position in the order of opening */
    bool is_bare;                       /* has the associated types of `decl` that no other protocol has, and that is all */
    struct TyProto *bare;               /* that one for this protocol; made when it is first needed */
    bool is_trial;                      /* demands what is tried out, not what `decl` does */
    struct TyProto *trial;              /* that one for this protocol */
    const struct TyGroup *group;        /* the protocols that demand each other in a circle, this one included */
    const GenSig *demands;              /* answer of ty_req_sig */
} TyProto;

typedef struct TyGroup { const Dcl *const *protos; uint32_t count; } TyGroup;      /* in ABI order */
typedef struct TyTrial { TyProto *proto; const GenReq *reqs; uint32_t count; } TyTrial;

typedef enum TyPropKind { TY_PROP_CONCRETE = 0, TY_PROP_SUPER } TyPropKind;
typedef struct TyProp { TyTerm key; TyPropKind kind; const Ty *type; bool dead; } TyProp;
typedef struct TyRule {
    TyTerm l, r;
    uint64_t hash;
    uint32_t next;
    bool dead;
    bool shape, covered;            /* see add_shape_of_proto */
} TyRule;
typedef struct TyRawConf { TyTerm key; TyProto *proto; } TyRawConf;

struct TyMachine {
    const GenSig *sig;              /* NULL for existentials and while it is worked out */
    const uint32_t *depth_counts;
    uint32_t depth_count, param_count;
    const GenParam *params;
    bool exist;                     /* the only own parameter is ty_exist_self; everything else is a constant */
    uint8_t inverses;               /* of the existential */
    bool global;                    /* the shared rules of the protocols */
    TyProto *bare;                  /* the signature of what this protocol demands: its Self is $0_0 */
    bool trial;                     /* protocols are what ty_trial_begin says */
    ONE_VEC(TyTerm) copyable, escapable;    /* associated types of which this is demanded */
    bool stated_only;               /* the conditions of conditional conformances have to follow from the rest */
    const TyProto *self;            /* global: the protocol whose Self is $0_0 at the moment */
    bool failed;                    /* contradiction, or something in it is not known */
    uint32_t longest;               /* left side among the rules of a signature */
    bool gave_up;                   /* failed because there was no end to it */
    bool changed;                   /* something was learned since this was cleared */
    bool unresolved;                /* some type could not be looked up yet */
    uint32_t depth;                 /* of reducing, against types that contain themselves */
    ONE_VEC(TyRule) rules;
    uint32_t *chains, chain_count;  /* by the hash of the left side: number + 1 of the newest rule; TyRule.next goes on */
    ONE_VEC(uint32_t) queue;
    ONE_VEC(TyProp) props;
    ONE_VEC(TyRawConf) confs;       /* demanded conformances; proto NULL: AnyObject */
    uint32_t *shapes;               /* parent of each parameter: packs of equal length */
    bool reduces_nothing;           /* no parameter has another type that stands for it */
    uint32_t effort;                /* rules and props that were added */
    uint32_t given, given_length;   /* what it was asked: how many rules, how many steps in the longest */
    Arena *arena;                   /* of its lists; types always go to the module */
};

struct TyRules *ty_rules_new(Arena *arena);
/* The record of a protocol, its rules included. NULL: something about it is not known. */
TyProto *ty_proto(OneCx *cx, const Dcl *proto);
/* The same, but while protocols are being opened their records may be used although they are not finished. */
TyProto *ty_proto_now(OneCx *cx, const Dcl *proto);
bool ty_proto_inherits(const TyProto *p, const TyProto *base);          /* or is the same */
TyProtoAssoc *ty_proto_assoc(const TyProto *p, StrView name);
/* Order of declarations in signatures: nesting depth, module, what is around them, name. */
int ty_decl_compare(OneCx *cx, const Dcl *a, const Dcl *b);
/* Order of parameters and associated types. */
int ty_dependent_compare(OneCx *cx, const Ty *a, const Ty *b);

/* Works out what follows from `reqs`. False: they contradict each other, or something is not known. */
bool ty_machine_solve(OneCx *cx, TyMachine *m, const GenReq *reqs, uint32_t count);
TyMachine *ty_machine_new(Arena *arena, const uint32_t *depth_counts, uint32_t depth_count, const GenParam *params,
                          uint32_t param_count);
/* Until ty_trial_end the protocols demand only what stands here, for machines with `trial` set: what a protocol demands
 * must not follow just from itself. False: it cannot be tried. */
bool ty_trial_begin(OneCx *cx, const TyTrial *trials, uint32_t count);
void ty_trial_end(OneCx *cx);
/* The type a string stands for; its last step is not reduced. */
const Ty *ty_term_type(OneCx *cx, TyMachine *m, TyTerm t);
/* Rule `number` of a signature if it says that a type conforms: *key: *proto. */
bool ty_rule_conforms(OneCx *cx, TyMachine *m, uint32_t number, TyTerm *key, TyProto **proto);
/* The protocol whose associated type stands at the end of the string for `t`: the one that inherits most. NULL: `t` is not
 * its own representative. */
const Dcl *ty_step_owner(OneCx *cx, TyMachine *m, const Ty *t);
/* `t` with associated types that the types in it have under `m`: of the same names, where others are written. */
const Ty *ty_by_name(OneCx *cx, const Ty *t, TyMachine *m);
/* Whether the string has symbols for parameters and associated types only. */
bool ty_term_is_type(OneCx *cx, TyTerm t);
uint32_t ty_machine_param(const TyMachine *m, const Ty *t);          /* number of the parameter that `t` starts with */
bool ty_same_shape(TyMachine *m, uint32_t a, uint32_t b);
TyTerm ty_term_reduced(OneCx *cx, TyMachine *m, TyTerm t);

/* The machine for a signature that ty_sig made; NULL for NULL. */
TyMachine *ty_machine(const GenSig *sig);
TyMachine *ty_exist_machine(OneCx *cx, const Ty *exist);
const Ty *ty_exist_self(OneCx *cx);
/* The machine that knows about the head of `t`, and `t` in its terms. False: there is none. */
bool ty_home(OneCx *cx, const Ty *t, TyMachine *env, TyMachine **m, const Ty **own);
/* And back: a type in terms of that machine, seen from where `t` is. */
const Ty *ty_from_home(OneCx *cx, const Ty *t, const Ty *own, TyMachine *env);

/* Reduced; TY_UNKNOWN if some base does not conform to the protocol whose associated type is taken. */
const Ty *ty_reduce_in(OneCx *cx, const Ty *t, TyMachine *m);
/* For types that are parameters or associated types under `m` after reducing. */
bool ty_machine_conforms(OneCx *cx, TyMachine *m, const Ty *t, TyProto *p);
bool ty_machine_is_class(OneCx *cx, TyMachine *m, const Ty *t);
const Ty *ty_machine_superclass(OneCx *cx, TyMachine *m, const Ty *t);  /* NULL: none */
bool ty_machine_copyable(OneCx *cx, TyMachine *m, const Ty *t, bool escapable);

/* A protocol without a witness table. */
bool ty_is_marker(OneCx *cx, const Dcl *proto);
/* The same as the functions of ty.h, for a signature that may still be in the making. */
TyAnswer ty_conforms_in(OneCx *cx, const Ty *t, const Dcl *proto, TyMachine *env, const Conf **out);
const Ty *ty_witness_type_in(OneCx *cx, const Conf *c, const Dcl *assoc, TyMachine *env);
const Ty *ty_assoc_in(OneCx *cx, const Ty *base, const Dcl *assoc, TyMachine *env);
const Ty *ty_superclass_in(OneCx *cx, const Ty *t, TyMachine *env);
bool ty_is_class_in(OneCx *cx, const Ty *t, TyMachine *env);
const Ty *ty_subst_in(OneCx *cx, const Ty *t, const Substs *subs, TyMachine *env);
/* The same without conformances at hand: they are looked up. */
const Ty *ty_subst_types_in(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *types, TyMachine *env);
const Substs *ty_substs_in(OneCx *cx, const GenSig *sig, const Ty *const *types, TyMachine *env);
const Substs *ty_nominal_substs_in(OneCx *cx, const Ty *t, TyMachine *env);
/* Conformance of a nominal type as declared, superclasses included: *cls is the type that states it. */
TyAnswer ty_stated(OneCx *cx, const Ty *t, const Dcl *proto, const DclConf **out, const Ty **cls, TyMachine *env);

#endif /* RAPIDC_ONE_TY_TABLE_H */
