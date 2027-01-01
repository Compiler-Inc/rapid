/* lw_cast.h: casts of a value that is there already. lw_cast.c has them; lw_pattern.c and lw_convert.c use them too. */
#ifndef RAPIDC_ONE_LW_CAST_H
#define RAPIDC_ONE_LW_CAST_H

#include "cast_levels.h"
#include "lw.h"

/* Consumes `v`, whose functions and metatypes are abstracted as for a T. `bridges`: between a Swift type and its
 * Objective-C class. */
bool lw_cast_value(LwFn *f, LwVal v, const Ty *from, const Ty *to, bool bridges, TlPattern pattern, LwVal *out);
/* `value as? to`; `type` is the Optional of the whole wanted type. */
bool lw_cast_opt(LwFn *f, const TtExpr *value, const CastLevels *levels, bool bridges, const Ty *type, SrcLoc loc, LwWant want,
                 LwVal *out);
/* `value is to` as a Builtin.Int1. NULL after a refusal. */
IrValue *lw_cast_test(LwFn *f, const TtExpr *value, const CastLevels *levels, bool bridges, SrcLoc loc);

#endif
