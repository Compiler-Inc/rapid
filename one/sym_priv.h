/*
 * sym_priv.h: the mangler that all sym_*.c share. Nobody else includes this.
 *
 * It writes names from Ty, Dcl and GenSig directly. A part that is not known sets `bad`, and sym_end then gives NULL:
 * no caller has to look at every step.
 */
#ifndef RAPIDC_ONE_SYM_PRIV_H
#define RAPIDC_ONE_SYM_PRIV_H

#include "sym.h"
#include "tt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Hashed table: what a name already contains, and names that were made before ---- */

typedef struct SymKey {
    const void *a, *b;             /* `a` is text of length `n` if text is set */
    uint32_t n, tag;
    bool text;
} SymKey;
typedef struct SymSlot { SymKey key; const void *value; uint32_t hash, stamp; } SymSlot;
typedef struct SymMap { SymSlot *slots; uint32_t cap, count, stamp; } SymMap;
/* The value of the key, or NULL. */
const void *sym_map_get(const SymMap *m, SymKey key);
void sym_map_put(Arena *arena, SymMap *m, SymKey key, const void *value);
void sym_map_clear(SymMap *m);     /* constant time */
static inline SymKey sym_key(const void *a, const void *b, uint32_t n, uint32_t tag) {
    SymKey k = {a, b, n, tag, false};
    return k;
}

/* ---- One name being written ---- */

typedef struct SymWord { uint32_t at, len; } SymWord;

typedef struct SymM {
    OneCx *cx;
    char *text; uint32_t len, cap;
    SymWord words[26]; uint32_t word_count;      /* the language's own limit: no more words are remembered */
    SymMap subs; uint32_t sub_count;
    const GenSig *sig;             /* the signature that dependent types belong to, or NULL */
    const GenSig *facts;           /* what is known of type parameters while `sig` is NULL; no name shows it */
    const Dcl *owner;              /* whose type is being written: its own `some` result has a short name */
    uint32_t merge_at, merge_len;  /* the last substitution, which the next one may join: AB is written AbC, AA A2A */
    uint32_t merge_width, merge_count;
    bool merge_std;
    bool of_closure;               /* the next function type is that of a closure, see put_param */
    const bool *literal;           /* which parameters of the next function type are `_const`; NULL: none */
    bool no_inverse;               /* `@_preInverseGenerics`: `~Copyable` is not mentioned */
    bool is_box_self;              /* the subject of a requirement in `any P<Int>` is being written */
    bool bad;
    struct SymM *next;             /* free list */
} SymM;

SymM *sym_begin(OneCx *cx);        /* writes "$s" */
/* The finished name in the module's arena, or NULL; gives `m` back. */
const char *sym_end(SymM *m);

void sym_put(SymM *m, const char *text);
void sym_put_index(SymM *m, uint32_t i);                    /* 0 is "_", 1 is "0_", 2 is "1_" */
void sym_put_ident(SymM *m, StrView name);
void sym_put_source_ident(SymM *m, StrView name);           /* the same for a name or label of the source */
void sym_put_module(SymM *m, const Dcl *module);
void sym_put_module_of(SymM *m, const Dcl *d);              /* or the one that `d` was in when it was new */
const char *sym_module_name(OneCx *cx, const Dcl *d);       /* the name of that module in symbols */
/* Both in one module, and neither or both of them moved there from the same one. */
bool sym_is_at_home(const OneCx *cx, const Dcl *ext, const Dcl *type);
void sym_put_type(SymM *m, const Ty *t, const GenSig *sig);
void sym_put_func(SymM *m, const TyFunc *f, bool is_list);   /* without the letter of the convention */
void sym_put_nominal(SymM *m, const Dcl *type);             /* struct, enum, class or protocol with its kind letter */
void sym_put_protocol(SymM *m, const Dcl *proto);           /* the short form without the kind letter */
/* What `sig` adds to `outer`; both may be NULL. False: nothing was written. */
bool sym_put_sig(SymM *m, const GenSig *sig, const GenSig *outer);
/* The same with `~Copyable` of parameters from another depth on. */
bool sym_put_sig_from(SymM *m, const GenSig *sig, const GenSig *outer, uint32_t inverse_depth);
/* The extension that a type is nested in, directly or not; NULL: none. */
const Dcl *sym_extension_around(const Dcl *type);
/* The same signature without `Sendable`, which `@preconcurrency` hides. */
const GenSig *sym_sig_before_concurrency(SymM *m, const GenSig *sig);
void sym_put_type_context(SymM *m, const Dcl *type_or_ext);  /* what stands before a member */
void sym_put_member_context(SymM *m, const Dcl *type_or_ext, const Dcl *member);
void sym_put_conformance(SymM *m, const DclConf *conf, bool applied);     /* applied: as thunks have it */
bool sym_req_holds(SymM *m, const GenReq *r, const GenSig *outer);         /* whether `outer` demands it already */
/* The names of an associated type below Self, each with its protocol. */
void sym_put_requirement_path(SymM *m, const Ty *t);
void sym_put_lowered(SymM *m, const IrSig *sig, const GenSig *outer);

/* sym_func.c: a function, variable, subscript, case, init or deinit with everything around it. */
void sym_put_entity(SymM *m, const Dcl *d, TlEntry entry);
/* `marks_static`: measured, the function that hands out a global never says that it is static. */
void sym_put_variable(SymM *m, const Dcl *var, const char *what, const char *suffix, bool marks_static);
void sym_put_context(SymM *m, const Dcl *d);                /* what is around `d` */
/* The code that local declarations are in: the closure `closure`, or else what belongs to `d`: a function, the value of a
 * variable or parameter, or for the module its top-level code. */
void sym_put_place(SymM *m, const TtBody *closure, const Dcl *d);
/* The same two for a body. */
void sym_place_of(OneCx *cx, const TtBody *body, const TtBody **closure, const Dcl **d);
void sym_put_name(SymM *m, const Dcl *d);                   /* with the text that makes it unique */
void sym_put_name_as(SymM *m, const Dcl *d, StrView name);  /* another variable of the same pattern */

/* ---- Shared answers ---- */

const Dcl *sym_storage_of(const Dcl *d);                    /* the variable of an accessor, else d */
bool sym_has_attr(const Dcl *d, const char *name);
bool sym_exposes_member(const Dcl *d);
/* The argument of `@name("text")`; empty if there is none. */
StrView sym_attr_text(const Dcl *d, const char *name);
const char *sym_plain_arg(OneCx *cx, StrView args);         /* `Name` of `@objc(Name)`, or NULL */
/* The name that a header or `@objc(Name)` gives a class or protocol; *out NULL: none. False: not known. */
bool sym_given_name(OneCx *cx, const Dcl *cls, const char **out);
/* The type of `d` as its symbol has it: without what `@preconcurrency` hides. NULL: not known. */
const Ty *sym_type_of(OneCx *cx, const Dcl *d);
/* S and one or two letters for some declarations of the standard library, or NULL. */
const char *sym_standard(OneCx *cx, const Dcl *d);
/* Name and kind letter of an imported C or Objective-C type. False: not known. */
typedef struct SymForeign { const char *name, *module, *kind; } SymForeign;
bool sym_foreign_type(OneCx *cx, const Dcl *d, SymForeign *out);
/* A struct or union without a name in C, which has one in Swift inside the C type around it. */
bool sym_foreign_inside(OneCx *cx, const Dcl *d);

typedef struct SymTable {
    SymMap names;
    struct RtBridge *bridge;       /* sym_bridge.c */
    SymM *free;
} SymTable;
SymTable *sym_table(OneCx *cx);

/* Remembered names. `tag` tells the kinds apart. A name that is not known is not remembered: it may be known later. */
enum {
    SYM_N_FUNC = 1, SYM_N_FOREIGN_FUNC, SYM_N_GLOBAL, SYM_N_ADDRESSOR, SYM_N_TOKEN, SYM_N_ONCE, SYM_N_WITNESS,
    SYM_N_VTABLE, SYM_N_FIELD, SYM_N_METADATA, SYM_N_METADATA_ACCESSOR, SYM_N_PATTERN, SYM_N_CLASS_STUB, SYM_N_CONFORMANCE, SYM_N_WITNESS_TABLE,
    SYM_N_OBJC_CLASS, SYM_N_NEEDS, SYM_N_PRIMARY, SYM_N_TEXT, SYM_N_RETROACTIVE, SYM_N_TABLE_FORM, SYM_N_ABI,
    SYM_N_COUNT
};
const char *sym_known(OneCx *cx, SymKey key);
const char *sym_keep(OneCx *cx, SymKey key, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_SYM_PRIV_H */
