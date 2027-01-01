/*
 * em_memo.h: the parts of a type that are at hand already while its metadata or a witness table is put together.
 *
 * For `some P` around `some P` around .. each level needs the metadata and the witness table of the level below, and that
 * table needs the metadata once more. Made again in each place, the code doubles with every level. So who asks first makes
 * room below the stack pointer, and what is ready is kept there until the answer is complete. The code in between has no
 * branches; only the loops for packs do, and nothing is kept or taken while one of their regions is open.
 */
#ifndef RAPIDC_ONE_EM_MEMO_H
#define RAPIDC_ONE_EM_MEMO_H

#include "em_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Makes the room, if there is none and `t` is deep enough for it. The answer is for em_memo_close, on every way out. */
EmMemo *em_memo_open(EmFn *e, const Ty *t);
void em_memo_close(EmFn *e, EmMemo *memo);

/* True if `inst` may end the block, touch dynamic pack stack state, or branch internally around a metadata lookup. */
bool em_memo_is_barrier(EmFn *e, const IrInst *inst);
/* Opens a block-scoped memo spanning straight-line instructions from `first` up to the next barrier.
 * Returns NULL when the segment has no repeated dependent generic/opaque lookups (0 bytes overhead). */
EmMemo *em_memo_block_open(EmFn *e, const IrInst *first);
void em_memo_block_close(EmFn *e, EmMemo *memo);

/* x0 = the metadata of `t`, or with `proto` its witness table. False, and no code: it is not at hand. `exists`: metadata that
 * need not be complete. */
bool em_memo_take(EmFn *e, const Ty *t, const Dcl *proto, bool exists);
/* Keeps what is in x0. Changes x16 and x17 only. */
void em_memo_keep(EmFn *e, const Ty *t, const Dcl *proto, bool exists);

#ifdef __cplusplus
}
#endif
#endif /* RAPIDC_ONE_EM_MEMO_H */
