/*
 * em_meta.h: what em_meta.c and em_conf.c share: the parts of a type or table that is put together while the program
 * runs. They wait below the stack pointer, since x0 to x17 do not survive the runtime; homes are not addressed through that.
 */
#ifndef RAPIDC_ONE_EM_META_H
#define RAPIDC_ONE_EM_META_H

#include "em_value.h"

#ifdef __cplusplus
extern "C" {
#endif

const AbiCall *keypath_words(OneCx *cx, const GenSig *sig, const Substs *subs, const GenSig *in);   /* em_keypath.c */

SrcLoc em_type_place(const EmFn *e);
bool em_type_refuse(EmFn *e, OneWhy why, OneCap cap, const char *what, const Ty *type);
#define EM_NO(e, why, cap, what, type) em_type_refuse(e, ONE_WHY_##why, ONE_CAP_##cap, what, type)

/* `words` words, until em_parts_close, which gets the answer of this. */
uint32_t em_parts_open(EmFn *e, uint32_t words);
void em_parts_close(EmFn *e, uint32_t bytes);
static inline EmMem em_part(uint32_t word) { return (EmMem){31, 8 * (int64_t)word}; }
void em_part_address(EmFn *e, int reg, uint32_t word);
/* One of them that is an array, in the same way. */
bool em_part_pack(EmFn *e, uint32_t word, const AbiArg *a, uint32_t *opened);
/* Word `word` = the metadata of `t`. With a request it need only exist. */
bool em_part_type(EmFn *e, uint32_t word, const Ty *t, uint32_t request);
/* Whether so many parts can be addressed. */
bool em_parts_fit(EmFn *e, uint32_t words, const Ty *t);

/* The arguments as metadata has them: lengths of packs, types and values, witness tables. The arrays of packs lie in regions
 * below the parts, *opened of them: then em_pack_above has the parts, and em_pack_close comes before em_parts_close. */
bool em_generic_words(EmFn *e, const AbiCall *words, uint32_t request, uint32_t *opened);
/* The record of a declaration in `t`: it exists or is asked for. */
bool em_type_record(EmFn *e, const Dcl *d, const Ty *t, SymLink *link);
/* The same for all that the name of `t` mentions. */
bool em_type_records(EmFn *e, const Ty *t);

/* x3, x4 = where the requirements of the protocol begin, and the one that is meant, as the runtime wants them. */
bool em_requirement(EmFn *e, const Dcl *proto, const DclReq *req, const Ty *t);

/* x0 = the metadata behind `some P`; with a number, the witness table that has it in the record of the opaque type. */
enum { EM_OPAQUE_TYPE = -1 };
bool em_opaque(EmFn *e, const Ty *t, uint32_t request, int64_t number);

#ifdef __cplusplus
}
#endif

/* The function that returns the metadata of a type that depends on nothing. NULL: not known. */
const char *em_type_accessor(EmModule *em, const Ty *t, SrcLoc loc);
/* Where a concrete/standalone witness table comes from (em_conf.c). */
bool em_conf_source(EmModule *em, const Conf *c, SrcLoc loc, const char **sym, bool *here, bool *call, bool *weak);
void em_conf_may_be_missing(EmModule *em, const char *symbol);
#endif /* RAPIDC_ONE_EM_META_H */
