/*
 * tree.h: demangled symbols as trees, and the declarations and types that they describe.
 */
#ifndef P16_TREE_H
#define P16_TREE_H

#include "mock.h"

typedef struct Node Node;
struct Node {
    const char *kind, *text;        /* `text` NULL: none */
    int64_t index;
    Node *child, *next;
};

typedef struct Sym { const char *name; Node *root; } Sym;
typedef struct Syms { ONE_VEC(Sym) v; } Syms;
/* Reads the output of `swift-demangle -expand`. */
void tree_read(Arena *arena, char *text, Syms *out);
void tree_reset(void);
/* Before each symbol. */
void conv_start(OneCx *cx, const Node *root);

static inline bool is(const Node *n, const char *kind) { return n && strcmp(n->kind, kind) == 0; }
const Node *kid(const Node *n, const char *kind);       /* the first child of that kind, or NULL */
const Node *nth(const Node *n, uint32_t i);
const Node *bare_node(const Node *n);                 /* without the Type nodes around it */

typedef struct Conv {
    OneCx *cx;
    const Dcl *owner;               /* whose own `some` type may occur */
    ONE_VEC(GenReq) known;          /* requirements of the signature at hand */
    const GenSig *outer;
    const char *skip;               /* why this symbol cannot be put into the model */
    bool guess;                     /* a fact that no symbol shows was assumed */
    bool in_extension;              /* the extension at hand is a real one, not how the type itself is written */
    uint32_t type_depth;            /* parameters above this depth belong to a type that may demand more than we see */
} Conv;

/* Looks through all symbols for the facts that declarations have: numbers of parameters, inherited protocols, ... */
void conv_facts(OneCx *cx, const Syms *syms);
const Ty *conv_type(Conv *c, const Node *n);
/* A function, variable, accessor, init, ... with everything around it. */
const Dcl *conv_entity(Conv *c, const Node *n, TlEntry *entry);
const Dcl *conv_context(Conv *c, const Node *n, bool innermost);
const Dcl *conv_nominal(Conv *c, const Node *n);
const GenSig *conv_sig(Conv *c, const Node *sig, const GenSig *outer, const Node *uses);
const DclConf *conv_conf(Conv *c, const Node *n);
const TtBody *conv_closure(Conv *c, const Node *n);
const IrSig *conv_lowered(Conv *c, const Node *n);
void conv_show(OneText *out, const Node *n);

#endif
