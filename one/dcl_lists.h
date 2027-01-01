/*
 * dcl_lists.h: what the files behind the ordered lists of dcl.h share: dcl_lists.c, dcl_vtable.c, dcl_requirements.c,
 * dcl_conformance.c, dcl_witness.c, dcl_opaque.c. Private to them.
 *
 * Every order and rule here was read off the output of the stock compiler for small programs; tests/one/P04 has them.
 */
#ifndef RAPIDC_ONE_DCL_LISTS_H
#define RAPIDC_ONE_DCL_LISTS_H

#include "dcl.h"
#include "lexer.h"

/* ---- Answers that are kept ----
 * One cell per question. "Not known" is kept too, unless it came about because a question further out was still open:
 * then the inner question is asked again later. */

typedef enum DlTopic {
    DL_FIELDS = 1, DL_CASES, DL_OVERRIDDEN, DL_SLOT, DL_VTABLE, DL_HERITAGE, DL_CLOSURE,
    DL_REQUIREMENTS, DL_UNWRITTEN, DL_STATED, DL_ISO, DL_CONFORMANCES, DL_ALL_PROTOCOLS, DL_IMPLEMENTS,
    DL_OPAQUE_SIG, DL_OPAQUE_GIVEN, DL_ROOTED, DL_INIT_FIELDS, DL_IMPLEMENTS_TYPES,
    DL_TOPIC_COUNT
} DlTopic;

typedef enum DlState { DL_NEW = 0, DL_OPEN, DL_KNOWN, DL_NOT_KNOWN } DlState;

typedef struct DlCell {
    DlState state;
    uint32_t depth;
    const void *items;
    uint32_t count;
    struct DclConf *record;         /* of the pair of a type and a protocol, once there was one */
} DlCell;

/* The cell of a question about `a`, or about the pair (a, b). */
DlCell *dl_cell(OneCx *cx, const void *a, DlTopic topic);
DlCell *dl_cell_of(OneCx *cx, const void *a, const void *b);
/* True: the caller has to work the answer out and must call dl_close afterwards. */
bool dl_open(OneCx *cx, DlCell *c);
bool dl_close(OneCx *cx, DlCell *c, bool known, const void *items, uint32_t count);
void dl_not_known(OneCx *cx, DlCell *c);        /* an answer that was put in without a question turns out not to be one */

typedef ONE_VEC(const Dcl *) DlVec;
typedef ONE_VEC(GenReq) DlReqs;
static inline Arena *dl_arena(OneCx *cx) { return cx->module->arena; }
/* Declarations with a number each. */
typedef struct DlMap { const Dcl **keys; uint32_t *values; uint32_t cap, count; } DlMap;
/* Where the number of `d` is kept, 0 at first. Good until the next call. */
uint32_t *dl_map_at(Arena *arena, DlMap *m, const Dcl *d);
/* A list without repetitions. */
typedef struct DlOnce { DlVec list; DlMap seen; } DlOnce;
bool dl_add_once(Arena *arena, DlOnce *v, const Dcl *d);        /* false: it was there */
/* Keeps the reason for dcl_why. Always false. */
bool dcl_unknown(OneCx *cx, const Dcl *d, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* ---- Facts ---- */

bool dl_has_attr(const Dcl *d, const char *name);               /* name with the `@` */
static inline bool dl_is_storage(const Dcl *d) { return d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT; }
static inline const Dcl *dl_storage_of(const Dcl *d) { return d->kind == DCL_ACCESSOR ? d->parent : d; }
static inline bool dl_is_class(const Dcl *d) { return d->kind == DCL_CLASS || d->kind == DCL_ACTOR; }
static inline bool dl_is_operator(const Dcl *d) {
    if (d->kind != DCL_FUNC || (d->ast && d->ast->kind == DECL_FUNC && d->ast->as.func_decl.name.backticked)) return false;
    return lexer_is_operator_name(d->name);
}
/* Same kind, name, `static` and argument labels. *known false: a list of parameters is missing. Measured: `postfix +++` in
 * a protocol counts as a repetition of an inherited `prefix +++`, so the two are not told apart here. */
bool dl_same_name(OneCx *cx, const Dcl *a, const Dcl *b, bool *known);
int dl_sv_compare(StrView a, StrView b);
/* The order in which protocols stand in signatures: module, what is around them, name. */
int dl_decl_compare(const Dcl *a, const Dcl *b);
/* dcl_source.c: subclasses neither inherit this init nor answer for it. */
bool dcl_init_ends_here(OneCx *cx, const Dcl *d);
/* The accessors that have an entry of their own, in the order of vtables and witness tables. False: not known. */
bool dl_entry_accessors(OneCx *cx, const Dcl *storage, const Dcl *out[DCL_ACC_COUNT], uint32_t *count);

/* ---- Types seen from another signature ----
 * `types` replace the parameters of `sig`, `in` is the signature of the result. Unlike ty_subst this needs no
 * conformances up front, so it works for a declaration that may turn out not to fit, and while a signature is built. */
typedef struct DlRepeat DlRepeat;   /* dcl_lists.c: which element of the packs stands for them in a `repeat` */
typedef struct DlPut {
    OneCx *cx;
    const GenSig *sig;
    const Ty *const *types;         /* an item may be NULL: not settled yet */
    const GenSig *in;
    uint32_t loose_depth;           /* parameters from this depth on are not in `in` yet; UINT32_MAX: all are */
    const Ty *self;                 /* stands for the dynamic Self of a class; NULL: that stays */
    DlRepeat *repeat;
} DlPut;
static inline DlPut dl_put_into(OneCx *cx, const GenSig *sig, const Ty *const *types, const GenSig *in) {
    return (DlPut){cx, sig, types, in, UINT32_MAX, NULL, NULL};
}
const Ty *dl_put(const DlPut *p, const Ty *t);                  /* NULL: cannot be told */
TyAnswer dl_meets(const DlPut *p, const GenReq *r);
TyAnswer dl_meets_all(const DlPut *p, const GenSig *sig);
uint32_t dl_param_index(const GenSig *sig, uint32_t depth, uint32_t index);     /* UINT32_MAX: none */
/* `outer` together with the parameters that `inner` declares itself and the requirements that it adds to those of
 * `around`, the signature of what contains it. `args` stand for the parameters of `around`, in terms of `outer`. *types:
 * the replacements for all parameters of `inner`. */
bool dl_extend_sig(OneCx *cx, const GenSig *outer, const GenSig *inner, const GenSig *around, const Ty *const *args,
                   uint32_t arg_count, const GenSig **out, const Ty *const **types);
/* The signature of a synthesized override and, when requested, its substitutions for the base initializer. */
bool dl_inherited_init(OneCx *cx, const Dcl *init, const Dcl *base, const GenSig **sig, const Substs **subs);
/* Forward the substitutions at a use through every inherited initializer to the owner of its defaults. */
const Substs *dl_default_substs(OneCx *cx, const Dcl *init, const Dcl *owner, const Substs *use, const GenSig *in);
/* The superclasses of a class are all known and come to an end; true for other types. To be asked before going up. */
bool dl_is_rooted(OneCx *cx, const Dcl *type);
/* An Objective-C instance method of a root class from a header (or of a protocol it adopts directly) is also a
 * method of the class object itself. */
bool dl_is_root_class_object_method(OneCx *cx, const Ty *inst, const Dcl *d);
/* `base` is `t` or a superclass of it. */
TyAnswer dl_is_subclass(OneCx *cx, const Ty *t, const Ty *base, const GenSig *in);
const Ty *dl_without_self(const Ty *t);                         /* K for the dynamic Self of K */

/* ---- What stands behind the colon ---- */

typedef struct DlStated {
    const Dcl *proto;
    bool nonisolated, preconcurrency, unchecked;
    const Ty *actor;                /* `@MainActor P` */
} DlStated;
typedef struct DlHeritage {
    ONE_VEC(DlStated) protos;       /* as written; those of an alias or composition in order */
    DlReqs reqs;                    /* of `P<Int>`, on PARAM(0,0) */
    const Ty *first_type;           /* superclass or raw type */
    bool any_object, not_copyable, not_escapable;
} DlHeritage;
/* One bound, `scope` tells the names in it. Adds to *out. */
bool dl_bound(OneCx *cx, const AstType *t, const Dcl *scope, DlHeritage *out);
const DlHeritage *dl_heritage(OneCx *cx, const Dcl *type_or_ext);               /* NULL: not known */

/* ---- Protocols (dcl_requirements.c) ---- */

bool dl_closure(OneCx *cx, const Dcl *proto, DclList *out);     /* itself and all it inherits, nearest first */
/* The associated type of that name of `proto` or of one it inherits. NULL: none, or not known. */
const Dcl *dl_assoc_named(OneCx *cx, const Dcl *proto, StrView name, bool *known);
bool dl_proto_overridden(OneCx *cx, const Dcl *d, const Dcl **out);

/* ---- Witnesses (dcl_witness.c) ---- */

/* Does an extension have a public default for this function, init, property or subscript of a protocol? False: not known. */
bool dl_has_default(OneCx *cx, const Dcl *req, bool *out);

/* ---- Conformances (dcl_conformance.c) ---- */

const Ty *dl_conf_self(OneCx *cx, const DclConf *conf);         /* the conforming type under conf->sig; NULL: unknown */
/* Every protocol that `type` or a superclass is stated to conform to, inherited ones included. */
bool dl_all_protocols(OneCx *cx, const Dcl *type, DclList *out);

#endif /* RAPIDC_ONE_DCL_LISTS_H */
