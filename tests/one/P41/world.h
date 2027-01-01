/*
 * world.h: answers tl.h, dcl.h and sym.h for C functions, so that the lowering of their bodies can be tested without
 * the type lowering and the importers. The Swift type of a C type has the shape that an imported one has: numbers are
 * structs around a builtin type, `double` two of them, pointers are Optional, a struct is one without known fields.
 */
#ifndef RAPIDC_TESTS_P41_WORLD_H
#define RAPIDC_TESTS_P41_WORLD_H

#include "cbody_int.h"
#include "importer.h"

void world_open(OneCx *cx, const ChHeaders *h);
/* The C type of a function; NULL if its declaration is not understood. `names`: of the parameters, if not NULL. */
const CbType *world_func_type(OneCx *cx, const Dcl *func, const StrView **names);

#endif /* RAPIDC_TESTS_P41_WORLD_H */
