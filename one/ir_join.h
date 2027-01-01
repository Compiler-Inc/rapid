#ifndef RAPIDC_ONE_IR_JOIN_H
#define RAPIDC_ONE_IR_JOIN_H

#include "ir.h"

/* Find a local switch or a conditional carrying additional arguments. */
bool ir_join_candidate(const IrFunc *f, bool *has_switch);

/* Thread one dispatch with known incoming discriminators and forward its
 * live parameters. The caller simplifies the new edges between rounds. */
bool ir_join_thread(IrFunc *f, Arena *arena, const bool *pinned);
void ir_join_cleanup(IrFunc *f, Arena *arena, const bool *pinned);
bool ir_join_fold_sum(IrFunc *f, Arena *arena);

#endif
