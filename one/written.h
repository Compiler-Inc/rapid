/*
 * written.h: rules about declarations and types as they are written, which hold whether anybody uses them or not. The
 * other stages ask only about what they need, so a mistake in a declaration that nothing refers to would pass: packs
 * without `each` or `repeat`, values that stand for types, macros without a role or a definition.
 */
#ifndef RAPIDC_ONE_WRITTEN_H
#define RAPIDC_ONE_WRITTEN_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* For the file `cx->file`, once the members are entered. False: the file is refused. */
bool one_check_written(OneCx *cx, SourceFile *file);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_WRITTEN_H */
