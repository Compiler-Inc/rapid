/*
 * harness.h: shared world and ordered-interpreter entry points for ownership proof checks.
 */
#ifndef PROOF_OWNERSHIP_HARNESS_H
#define PROOF_OWNERSHIP_HARNESS_H

#include "../P08/world.h"

/* One way only: the answers of `cond` and whether each `try_apply` throws, in order. Gives up at the first question after them. */
Run run_way(World *w, const IrFunc *f, const uint8_t *answers, uint32_t count);
/* With a rest of the program: a call keeps some of what it is given, lets go what it kept, and may give back an object that is
 * there already. The trace also says which objects each call sees. */
Run run_shared(World *w, const IrFunc *f, uint64_t path);

#endif
