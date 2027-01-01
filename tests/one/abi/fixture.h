#ifndef TEST_ONE_ABI_FIXTURE_H
#define TEST_ONE_ABI_FIXTURE_H

#include "one_abi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

/* Standalone fixtures supply deliberately known layouts. Tests can also
 * specify missing facts and verify that the classifier refuses the call. */
Dcl *fx_decl(OneCx *cx, DclKind kind, const char *name, uint32_t flags, const GenSig *gen);
const Ty *fx_type(OneCx *cx, Ty value, TlInfo info);
const Ty *fx_record(OneCx *cx, const Dcl *decl, const Ty *const *args, uint32_t nargs,
                    const Ty *const *fields, const uint32_t *offsets, uint32_t count,
                    uint32_t size, uint32_t align);
const Ty *fx_meta(OneCx *cx, const Ty *instance, TyMetaRep rep);
const GenSig *fx_gen(OneCx *cx, const GenSig *sig);
const IrSig *fx_sig(OneCx *cx, const IrSig *sig);
void fx_actor(const Dcl *d);                                          /* what dcl_known answers for Actor */
void fx_requirements(const Dcl *proto, const DclReq *items, uint32_t count);
const Ty *fx_opaque(OneCx *cx, const char *text);
void fx_generics(const Dcl *d, const GenSig *gen);
void fx_conditions(const Dcl *type, const GenSig *sig);   /* the signature of its conformances, all conditional */
void fx_word(const Dcl *d);                       /* values take one word */
void fx_foreign(const Dcl *d);                    /* from a header */
void fx_one_word(const Ty *t);                    /* as fx_word, for one bound type */
void fx_witness(const Dcl *d, const Dcl *assoc, const Ty *type);
void fx_bound(const Dcl *assoc, const Ty *type);
const Ty *fx_enum(OneCx *cx, const Ty *payload, uint32_t cases, uint32_t size, uint32_t align);
void abi_test_generics(OneCx *cx);
void abi_test_contexts(OneCx *cx);
void abi_test_foreign(OneCx *cx);
void abi_test_printing(OneCx *cx);

static inline TlInfo fx_fixed(uint32_t size, uint32_t align) {
    TlInfo i = {.is = {.known = true, .trivial = true, .copyable = true},
                .fixed = true, .takable = true, .size = size, .align = align,
                .stride = size ? (size + align - 1) & ~(align - 1) : 1};
    return i;
}

#endif
