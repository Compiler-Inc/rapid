/*
 * keypath.h: what lw_keypath.c, em_keypath.c and rec_keypath.c share, and what lw_place.c calls for places behind a key path.
 */
#ifndef RAPIDC_ONE_KEYPATH_H
#define RAPIDC_ONE_KEYPATH_H

#include "ir.h"
#include "tt.h"

struct EmModule;
struct LwFn;
struct LwPlace;
struct LwVal;
struct LwWant;

/* ---- lw_keypath.c ---- */

/* The way to the accessors of a property or subscript. The record needs it too, and a part does not say it. */
TtDispatch keypath_dispatch(OneCx *cx, const Dcl *d);
/* Whether the memory of a stored property can be read and written as the value itself. */
bool keypath_is_plain(OneCx *cx, const Dcl *storage, const Ty *value, const Ty *base, const GenSig *sig);
const Ty *keypath_base(const IrKeyPath *kp, uint32_t part);          /* the type that part begins with */
bool keypath_changes_base(OneCx *cx, const IrKeyPath *kp, uint32_t part);   /* its setter needs the base's memory */
/* The function behind an accessor's symbol. In a generic key path the runtime passes generic arguments in memory, so
 * the symbol is an adapter in front of a body with a symbol of its own. */
const char *keypath_body_symbol(OneCx *cx, const IrKeyPath *kp, const char *symbol);
IrFunc *keypath_accessor(IrModule *m, const IrKeyPath *kp, uint32_t part, uint32_t which, SrcLoc loc);

/* Places of the kind PLACE_KEYPATH: `base` is the root, args[0] the key path with its type in arg_types[0]. */
struct LwPlace *keypath_place(struct LwFn *f, const TtExpr *e, IrAccess access);
bool keypath_get(struct LwFn *f, struct LwPlace *p, struct LwWant want, struct LwVal *out);
bool keypath_set(struct LwFn *f, struct LwPlace *p, struct LwVal value);
IrValue *keypath_modify(struct LwFn *f, struct LwPlace *p);

/* ---- em_keypath.c ---- */

/* The generic arguments as a function without other arguments would get them: that is the order in which they lie in
 * memory, one word each. NULL and count 0 without generics. */
const struct AbiCall *keypath_words(OneCx *cx, const GenSig *sig, const Substs *subs, const GenSig *in);

typedef struct KeyPathArgs {         /* the captured arguments of one part, in memory */
    uint32_t *offsets;               /* from the first one, by argument */
    uint32_t size, align;            /* size not rounded */
    bool trivial;
} KeyPathArgs;
bool keypath_args(OneCx *cx, const IrKeyPath *kp, uint32_t part, SrcLoc loc, KeyPathArgs *out);
static inline uint32_t keypath_round(uint32_t n, uint32_t align) { return (n + align - 1) & ~(align - 1); }

/* Where the arguments of all parts lie in the memory that a literal fills in, one after the other behind the generic
 * arguments. NULL after a refusal. */
const uint32_t *keypath_buffer(OneCx *cx, const IrKeyPath *kp, SrcLoc loc, uint32_t *size);

typedef struct KeyPathWrite {        /* one pattern being written */
    struct EmModule *em;
    const IrKeyPath *kp;
    const char *symbol;              /* of the pattern */
    uint32_t words;                  /* generic arguments */
    SrcLoc loc;
} KeyPathWrite;

/* Writes what stands behind the accessors' symbols if the key path is generic; once in an object. */
bool keypath_write_adapters(KeyPathWrite *w, uint32_t part);
/* The functions that say how large the captured arguments are, and that move them into an instance. */
bool keypath_write_layout(KeyPathWrite *w, uint32_t part, const KeyPathArgs *args, const char **symbol);
bool keypath_write_init(KeyPathWrite *w, uint32_t part, const KeyPathArgs *args, const char **symbol);
/* destroy, NULL if there is nothing to do, and copy */
bool keypath_write_witnesses(KeyPathWrite *w, uint32_t part, const KeyPathArgs *args, const char **destroy, const char **copy);
/* A function that returns the selector `reference` holds; one that finds a witness table for an argument of a component. */
bool keypath_write_selector(KeyPathWrite *w, const char *symbol, const char *reference);
bool keypath_write_table(KeyPathWrite *w, const char *symbol, const Conf *conf, int64_t opened_word);

/* ---- rec_keypath.c ---- */

/* The descriptor other modules find a property or subscript of this one by. For whoever writes what the module offers. */
bool rec_property_descriptor(struct EmModule *em, const Dcl *storage, SrcLoc loc);

#endif
