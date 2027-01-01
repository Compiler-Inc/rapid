/*
 * cast_levels.h: which levels of Optional a cast takes off the value before it asks the runtime. The one place that knows
 * the rule; the tree builder and the lowering both ask here.
 *
 * Measured on the SIL of the stock compiler (tests/features/casting/optional_*). Let the value have H levels of Optional
 * around it and the wanted type W, with D inside.
 *   - `is` with W >= H, and any cast with W > H or to the type that the value has already: nothing is taken off.
 *   - D is a type parameter, an associated or an opaque type that is not bound to a class: it may be an Optional itself.
 *     The W outer levels are taken off, the rest stays part of the value.
 *   - D is Any or AnyObject, or an existential or AnyHashable whose protocols the whole value conforms to, with its
 *     Optionals: nothing is taken off, the Optional itself is cast. But one Optional around a reference or a metatype is
 *     taken off for AnyObject: such a nil is no object, while that of a value becomes one.
 *   - else all H levels are taken off. A nil in one of the H - W outer ones makes the cast fail. A nil in one of the
 *     others is a nil of the result.
 * A pattern is simpler: whatever the type is, the H - W outer levels are matched against `some` first, and the rest is
 * cast as it is.
 */
#ifndef RAPIDC_ONE_CAST_LEVELS_H
#define RAPIDC_ONE_CAST_LEVELS_H

#include "ty.h"

typedef struct CastLevels {
    uint32_t extra;             /* taken off first; nil there: the cast fails */
    uint32_t kept;              /* taken off next; nil there: the result is nil at that level */
    const Ty *from, *to;        /* what the runtime casts then */
} CastLevels;

/* `test`: the cast is an `is`. False: a conformance that decides is not known. */
bool cast_levels(OneCx *cx, const Ty *from, const Ty *to, bool test, const GenSig *sig, CastLevels *out);

/* The levels that a pattern takes off, for `from as to` or `is to` in a pattern. */
uint32_t cast_pattern_levels(OneCx *cx, const Ty *from, const Ty *to);

#endif
