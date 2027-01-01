/*
 * mock.h: a small stand-in for ty_*.c and dcl_*.c, filled by tree.c from demangled stock symbols.
 */
#ifndef P16_MOCK_H
#define P16_MOCK_H

#include "sdk_image.h"
#include "sym_priv.h"

typedef struct MkDcl {
    Dcl d;                          /* first: a Dcl of the mock is always one of these */
    const GenSig *sig;
    const Ty *type;
    DclParam *params;
    uint32_t param_count;
    const char *abi_name;           /* module */
    const char *discriminator;
    uint32_t local_index;
    const struct TtBody *around;
    bool local, foreign, facts;
    DclReach reach;                 /* DCL_HERE if nothing is said */
    uint32_t introduced;
    const Dcl *nominal;             /* extension */
    SdkForeign c;
    uint32_t opaque_count;
    ONE_VEC(DclReq) reqs;           /* protocol */
    ONE_VEC(StrView) assoc;         /* protocol: names of its associated types */
    ONE_VEC(const Dcl *) assoc_dcls;
} MkDcl;

static inline MkDcl *mk(const Dcl *d) { return (MkDcl *)(uintptr_t)d; }

/* One table of texts for everything that is made once. */
void mk_reset(void);                 /* everything that was made is forgotten */
const void *mk_find(OneCx *cx, const char *key);
void mk_store(OneCx *cx, const char *key, const void *value);

MkDcl *mk_dcl(OneCx *cx, DclKind kind, const char *name, const Dcl *parent);
/* It has `@_originallyDefinedIn` with the name that its module has in symbols. */
void mk_moved(OneCx *cx, MkDcl *d);
MkDcl *mk_module(OneCx *cx, const char *name);
/* The associated type `name` that `proto` declares. */
const Dcl *mk_assoc(OneCx *cx, const Dcl *proto, StrView name);
const GenSig *mk_sig(OneCx *cx, const uint32_t *counts, uint32_t depths, const GenParam *params, const GenReq *reqs,
                     uint32_t req_count);
const Ty *mk_params_of(OneCx *cx, const Dcl *type);

#endif
