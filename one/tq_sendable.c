/*
 * tq_sendable.c: whether values of a type can be shared. Delegates to dcl_sendable so expression checking and
 * declaration/body concurrency checking agree on implicit Sendable, global actors, conditional conformances,
 * foreign types, functions, metatypes, and existentials.
 */
#include "tq_checker.h"

#include "dcl_sendable.h"

TyAnswer tq_shares(TqFile *f, const Ty *t, const GenSig *in) {
    return dcl_sendable(f->cx, t, in).answer;
}
