/*
 * rec_conf.h: between rec_protocol.c and rec_conf.c, which describe protocols and conformances for compiler/conf.h.
 */
#ifndef RAPIDC_ONE_REC_CONF_H
#define RAPIDC_ONE_REC_CONF_H

#include "conf.h"
#include "em.h"
#include "sym_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* False, always. `why` as in one.h; without a text the reason is that of the records (em->rt). */
bool rec_conf_refuse(EmModule *em, OneWhy why, SrcLoc loc, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

/* Has a witness table: no marker, and not of Objective-C. */
bool rec_has_table(OneCx *cx, const Dcl *proto);
/* The symbol of the table for `any Error: Error`; it has the name of the protocol. NULL: not known. */
const char *rec_table_of_itself(OneCx *cx, const Conf *c);

/* The entries of `is` are those of dcl_requirements, in the same order; this is checked. */
typedef struct RecProtocol {
    ConfProtocol is;
    const GenSig *sig;               /* its requirement i is is.reqs[i] */
    const DclReq *entries;
    uint32_t entry_count;
    const DclReq **members;          /* the entry of is.members[i] */
    const DclReq **assocs;           /* the entry of is.assocs[i] */
} RecProtocol;
/* NULL after a refusal. */
const RecProtocol *rec_protocol(EmModule *em, const Dcl *proto, SrcLoc loc);

/* `t` with the types that stand behind the `some` results in it, as far as this file may know them: records never name an
 * opaque type of their own file. An unknown type if one is to be known and is not. */
const Ty *rec_look_behind(OneCx *cx, const Ty *t, const GenSig *in);

/* Around the code of a small function that a record points to: `words` words of its frame lie at [x29, #-8 * n], n from 1
 * on, where em_recover finds what plan->arguments says is there. The type and the tables that it needs come from
 * em_witness_table and em_metadata, in terms of e->f->generics. */
void rec_code_begin(EmFn *e, const char *symbol, uint32_t words);
void rec_code_end(EmFn *e);

/* The table for the default of an associated type, in the generic context of the protocol. */
bool rec_default_table(EmModule *em, SrcLoc loc, const char *symbol, const Dcl *proto, const GenSig *sig, const Conf *table);

/* A maker calls rec_begin first. It refuses if the object is spoilt already, as it is after the first refusal: later
 * records would only repeat that reason as if it were theirs. rec_finish comes when the rt_* and conf_* functions are
 * done, `ok` is what they said. It tells em_range about the functions that were written into __text behind `start`; false
 * after a refusal. */
bool rec_begin(EmModule *em, const RqItem *item, uint32_t *start);
bool rec_finish(EmModule *em, bool ok, uint32_t start, const RqItem *item);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_REC_CONF_H */
