/*
 * dcl_sendable.h: whether values of a type may be shared between tasks and actors. The one place that answers it.
 *
 * It says more than ty_conforms, which finds only what is stated: here structs and enums of this module are Sendable if
 * their parts are, types of a global actor and actors always, functions by their type, tuples by their elements.
 */
#ifndef RAPIDC_ONE_DCL_SENDABLE_H
#define RAPIDC_ONE_DCL_SENDABLE_H

#include "dcl.h"

typedef struct DclSendable {
    TyAnswer answer;               /* CANNOT_TELL: a fact is missing; whoever asks has to refuse */
    const Ty *part;                /* NO: the type inside that is to blame, the type itself if nothing inside is */
} DclSendable;

/* `t` may be formal or lowered. `sig`: what its generic parameters belong to, or NULL. */
DclSendable dcl_sendable(OneCx *cx, const Ty *t, const GenSig *sig);
/* `nonisolated(unsafe)` is written on it: nobody checks how it is shared. */
bool dcl_is_unsafe(const Dcl *d);
/* What is written on the declaration itself. */
typedef struct DclIsoWords {
    uint32_t actors;               /* how many global actors */
    bool nonisolated, sendable;    /* `nonisolated` in any form, @Sendable */
    bool wrapped;                  /* a property wrapper */
    SrcLoc nonisolated_at, sendable_at;
} DclIsoWords;
bool dcl_iso_words(OneCx *cx, const Dcl *d, DclIsoWords *out);           /* false: an attribute is not known */
/* The file that is compiled imports the module of `t` with @preconcurrency: that its types are not Sendable is excused. */
TyAnswer dcl_is_excused(OneCx *cx, const Ty *t);
/* It is marked @preconcurrency itself, or comes from a header: what it says about Sendable only gives warnings, and those
 * are not reported yet. `d` may be NULL. */
bool dcl_predates_concurrency(OneCx *cx, const Dcl *d);

#endif
