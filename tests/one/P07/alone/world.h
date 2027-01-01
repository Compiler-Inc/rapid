/*
 * world.h: stand-ins for the declarations (dcl.h) and the lowering (tl.h), for the tests of the IR. The declarations
 * are lines of a table in world.c. The types are the real ones.
 */
#ifndef P07_WORLD_H
#define P07_WORLD_H

#include "ir_priv.h"
#include "one_abi.h"

OneCx *world_new(void);
void world_free(OneCx *cx);
const Dcl *world_named(const char *full_name);         /* as in the table: "M.C.n" */
const Ty *world_ty(OneCx *cx, const char *text);

#endif
